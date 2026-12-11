/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fallback H.264 container writers used when gst-plugins-good (qtmux /
 * matroskamux) is not installed. DS containerType still selects MP4 vs MKV.
 * One optional audio track (AAC, Opus or S16LE PCM, as qtmux / matroskamux
 * store them) is written next to the video; the file is written once every
 * requested track has ended.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "sr_mux.h"

#include <string.h>

GST_DEBUG_CATEGORY_STATIC(gst_nvdssr_mux_debug);
#define GST_CAT_DEFAULT gst_nvdssr_mux_debug

typedef struct {
    guint32 size;
    guint32 flags;
} SrSample;

typedef struct {
    guint32 size;
    GstClockTime pts; /* stream PTS; filled in when the buffer had none */
    GstClockTime dur; /* GST_CLOCK_TIME_NONE when unknown */
} SrAudioSample;

typedef enum { SR_AUDIO_NONE, SR_AUDIO_AAC, SR_AUDIO_OPUS, SR_AUDIO_PCM } SrAudioCodec;

typedef struct {
    GstElement parent;
    GMutex lock; /* video and audio arrive on their own streaming threads */
    GstPad *src;
    GstPad *video;
    GstPad *audio;
    GArray *samples;
    GByteArray *mdat;
    GstBuffer *codec_data;
    GstClockTime video_t0; /* PTS of the first video sample */
    guint width;
    guint height;
    guint fps_n;
    guint fps_d;
    gboolean got_caps;
    gboolean sent_file;
    gboolean video_eos;
    gboolean is_mkv;
    /* audio track */
    GArray *asamples;
    GByteArray *amdat;
    SrAudioCodec acodec;
    guint arate;
    guint achannels;
    GstBuffer *acodec_data; /* AAC AudioSpecificConfig or Opus OpusHead */
    gboolean audio_eos;
} SrMux;

typedef struct {
    GstElementClass parent_class;
} SrMuxClass;

enum { SR_MUX_MP4, SR_MUX_MKV };

static GstStaticPadTemplate sr_src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static GstStaticPadTemplate sr_video_template = GST_STATIC_PAD_TEMPLATE(
    "video_%u", GST_PAD_SINK, GST_PAD_REQUEST, GST_STATIC_CAPS("video/x-h264"));

static GstStaticPadTemplate sr_audio_template = GST_STATIC_PAD_TEMPLATE(
    "audio_%u", GST_PAD_SINK, GST_PAD_REQUEST,
    GST_STATIC_CAPS("audio/mpeg, mpegversion=(int)4, stream-format=(string)raw; "
                    "audio/x-opus; "
                    "audio/x-raw, format=(string)S16LE, layout=(string)interleaved"));

static void sr_mux_ensure_debug(void)
{
    static gsize once = 0;
    if (g_once_init_enter(&once)) {
        GST_DEBUG_CATEGORY_INIT(gst_nvdssr_mux_debug, "nvdssrmux", 0, "nvdssr mux fallback");
        g_once_init_leave(&once, 1);
    }
}

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static void ba_u8(GByteArray *b, guint8 v)
{
    g_byte_array_append(b, &v, 1);
}

static void ba_u16(GByteArray *b, guint16 v)
{
    guint8 p[2] = {(guint8)(v >> 8), (guint8)v};
    g_byte_array_append(b, p, 2);
}

static void ba_u32(GByteArray *b, guint32 v)
{
    guint8 p[4] = {(guint8)(v >> 24), (guint8)(v >> 16), (guint8)(v >> 8), (guint8)v};
    g_byte_array_append(b, p, 4);
}

static void ba_fourcc(GByteArray *b, const char *cc)
{
    g_byte_array_append(b, (const guint8 *)cc, 4);
}

static void ba_box_size(GByteArray *b, guint offset)
{
    guint32 size = (guint32)(b->len - offset);
    b->data[offset + 0] = (guint8)(size >> 24);
    b->data[offset + 1] = (guint8)(size >> 16);
    b->data[offset + 2] = (guint8)(size >> 8);
    b->data[offset + 3] = (guint8)size;
}

static guint ba_box_begin(GByteArray *b, const char *cc)
{
    guint off = b->len;
    ba_u32(b, 0);
    ba_fourcc(b, cc);
    return off;
}

static void ba_bytes(GByteArray *b, const guint8 *p, gsize n)
{
    if (p && n)
        g_byte_array_append(b, p, (guint)n);
}

static void ebml_id(GByteArray *b, guint32 id)
{
    if (id > 0xFFFFFFu)
        ba_u32(b, id);
    else if (id > 0xFFFFu) {
        ba_u8(b, (guint8)(id >> 16));
        ba_u16(b, (guint16)id);
    }
    else if (id > 0xFFu)
        ba_u16(b, (guint16)id);
    else
        ba_u8(b, (guint8)id);
}

/* EBML variable-size integer: 1..8 bytes; all value bits set means "unknown". */
static void ebml_size(GByteArray *b, guint64 size)
{
    guint len = 1;
    while (len < 8 && size >= (G_GUINT64_CONSTANT(1) << (7 * len)) - 1)
        len++;
    for (guint i = 0; i < len; i++) {
        guint8 v = (guint8)(size >> (8 * (len - 1 - i)));
        if (i == 0)
            v |= (guint8)(0x80u >> (len - 1));
        ba_u8(b, v);
    }
}

static void ebml_elem_bytes(GByteArray *b, guint32 id, const guint8 *p, gsize n)
{
    ebml_id(b, id);
    ebml_size(b, n);
    ba_bytes(b, p, n);
}

static void ebml_elem_u(GByteArray *b, guint32 id, guint64 v)
{
    guint8 tmp[8];
    guint n = 1;
    guint64 t = v;
    while (t > 0xFFu) {
        t >>= 8;
        n++;
    }
    for (guint i = 0; i < n; i++)
        tmp[i] = (guint8)(v >> (8 * (n - 1 - i)));
    ebml_elem_bytes(b, id, tmp, n);
}

/* Drop queued samples; a flush keeps the negotiated caps. */
static void sr_mux_drop_video(SrMux *self)
{
    g_array_set_size(self->samples, 0);
    g_byte_array_set_size(self->mdat, 0);
    self->video_t0 = GST_CLOCK_TIME_NONE;
    self->video_eos = FALSE;
    self->sent_file = FALSE;
}

static void sr_mux_drop_audio(SrMux *self)
{
    g_array_set_size(self->asamples, 0);
    g_byte_array_set_size(self->amdat, 0);
    self->audio_eos = FALSE;
    self->sent_file = FALSE;
}

/* The audio format is kept: it is the stream's, and its caps event is not
 * sent again after READY. */
static void sr_mux_reset(SrMux *self)
{
    sr_mux_drop_video(self);
    sr_mux_drop_audio(self);
    if (self->codec_data) {
        gst_buffer_unref(self->codec_data);
        self->codec_data = NULL;
    }
    self->got_caps = FALSE;
    self->width = 0;
    self->height = 0;
    self->fps_n = 30;
    self->fps_d = 1;
}

static GstBuffer *nal_to_avc(GstBuffer *in, GstBuffer **codec_inout)
{
    GstMapInfo map;
    const guint8 *p;
    gsize n, i = 0;
    GByteArray *out;
    GByteArray *sps = NULL, *pps = NULL;

    if (!gst_buffer_map(in, &map, GST_MAP_READ))
        return NULL;
    p = map.data;
    n = map.size;
    if (n >= 4 && p[0] == 0 && p[1] == 0 && (p[2] == 1 || (p[2] == 0 && p[3] == 1))) {
        out = g_byte_array_new();
        while (i + 3 < n) {
            gsize sc, nal_start, nal_end, nal_len;
            guint8 nal_type;
            while (i + 3 < n && !(p[i] == 0 && p[i + 1] == 0 &&
                                  (p[i + 2] == 1 || (p[i + 2] == 0 && p[i + 3] == 1))))
                i++;
            if (i + 3 >= n)
                break;
            sc = (p[i + 2] == 1) ? 3 : 4;
            nal_start = i + sc;
            i = nal_start;
            nal_end = n;
            while (i + 3 < n) {
                if (p[i] == 0 && p[i + 1] == 0 &&
                    (p[i + 2] == 1 || (p[i + 2] == 0 && p[i + 3] == 1))) {
                    nal_end = i;
                    break;
                }
                i++;
            }
            if (nal_end <= nal_start)
                continue;
            nal_len = nal_end - nal_start;
            nal_type = p[nal_start] & 0x1f;
            if (nal_type == 7) {
                if (sps)
                    g_byte_array_unref(sps);
                sps = g_byte_array_new();
                g_byte_array_append(sps, p + nal_start, (guint)nal_len);
            }
            else if (nal_type == 8) {
                if (pps)
                    g_byte_array_unref(pps);
                pps = g_byte_array_new();
                g_byte_array_append(pps, p + nal_start, (guint)nal_len);
            }
            if (nal_type != 7 && nal_type != 8 && nal_type != 9) {
                ba_u32(out, (guint32)nal_len);
                g_byte_array_append(out, p + nal_start, (guint)nal_len);
            }
            i = nal_end;
        }
        if (!*codec_inout && sps && pps && sps->len >= 4) {
            GByteArray *avcc = g_byte_array_new();
            ba_u8(avcc, 1);
            ba_u8(avcc, sps->data[1]);
            ba_u8(avcc, sps->data[2]);
            ba_u8(avcc, sps->data[3]);
            ba_u8(avcc, 0xff);
            ba_u8(avcc, 0xe1);
            ba_u16(avcc, (guint16)sps->len);
            g_byte_array_append(avcc, sps->data, sps->len);
            ba_u8(avcc, 1);
            ba_u16(avcc, (guint16)pps->len);
            g_byte_array_append(avcc, pps->data, pps->len);
            *codec_inout = gst_buffer_new_memdup(avcc->data, avcc->len);
            g_byte_array_unref(avcc);
        }
        if (sps)
            g_byte_array_unref(sps);
        if (pps)
            g_byte_array_unref(pps);
        gst_buffer_unmap(in, &map);
        if (!out->len) {
            g_byte_array_unref(out);
            return NULL;
        }
        {
            GstBuffer *buf = gst_buffer_new_memdup(out->data, out->len);
            gst_buffer_copy_into(buf, in, GST_BUFFER_COPY_TIMESTAMPS | GST_BUFFER_COPY_FLAGS, 0, 0);
            g_byte_array_unref(out);
            return buf;
        }
    }
    gst_buffer_unmap(in, &map);
    return gst_buffer_ref(in);
}

static void mp4_put_ftyp(GByteArray *b)
{
    guint off = ba_box_begin(b, "ftyp");
    ba_fourcc(b, "isom");
    ba_u32(b, 0x200);
    ba_fourcc(b, "isom");
    ba_fourcc(b, "iso2");
    ba_fourcc(b, "avc1");
    ba_fourcc(b, "mp41");
    ba_box_size(b, off);
}

static void mp4_put_avc1(GByteArray *b, SrMux *self)
{
    guint off = ba_box_begin(b, "avc1");
    guint8 reserved6[6] = {0};
    guint8 compressor[32] = {0};
    GstMapInfo map;
    g_byte_array_append(b, reserved6, 6);
    ba_u16(b, 1);
    ba_u16(b, 0);
    ba_u16(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u16(b, (guint16)(self->width ? self->width : 160));
    ba_u16(b, (guint16)(self->height ? self->height : 120));
    ba_u32(b, 0x00480000);
    ba_u32(b, 0x00480000);
    ba_u32(b, 0);
    ba_u16(b, 1);
    g_byte_array_append(b, compressor, 32);
    ba_u16(b, 0x0018);
    ba_u16(b, 0xffff);
    if (self->codec_data && gst_buffer_map(self->codec_data, &map, GST_MAP_READ)) {
        guint avcc = ba_box_begin(b, "avcC");
        ba_bytes(b, map.data, map.size);
        ba_box_size(b, avcc);
        gst_buffer_unmap(self->codec_data, &map);
    }
    ba_box_size(b, off);
}

/* Presentation time of sample i in ms: frames are 1/framerate apart. */
static guint64 sample_ms(SrMux *self, guint64 i)
{
    return gst_util_uint64_scale_round(i * self->fps_d, 1000, self->fps_n);
}

/* ---------- audio timing ---------- */

/* Duration of one packet when the buffer carries none and no next packet
 * follows: AAC 1024 samples, Opus 20 ms, PCM its byte size. */
static GstClockTime audio_default_dur(const SrMux *self, const SrAudioSample *s)
{
    switch (self->acodec) {
        case SR_AUDIO_AAC:
            return gst_util_uint64_scale_round(1024, GST_SECOND, self->arate);
        case SR_AUDIO_PCM:
            return gst_util_uint64_scale_round(s->size / (2u * self->achannels), GST_SECOND,
                                               self->arate);
        default:
            return 20 * GST_MSECOND;
    }
}

/* Start of audio packet i from the first audio packet, ns. */
static GstClockTime audio_rel(const SrMux *self, guint i)
{
    const SrAudioSample *s0 = &g_array_index(self->asamples, SrAudioSample, 0);
    const SrAudioSample *s = &g_array_index(self->asamples, SrAudioSample, i);
    return s->pts > s0->pts ? s->pts - s0->pts : 0;
}

/* Packets last until the next one starts; the last one its duration. */
static GstClockTime audio_last_dur(const SrMux *self)
{
    const SrAudioSample *s = &g_array_index(self->asamples, SrAudioSample, self->asamples->len - 1);
    return GST_CLOCK_TIME_IS_VALID(s->dur) ? s->dur : audio_default_dur(self, s);
}

/* How long after the first video frame the audio starts, ns. Audio that
 * starts first is placed at the video start. */
static GstClockTime audio_offset(const SrMux *self)
{
    GstClockTime a0;
    if (!self->samples->len || !self->asamples->len || !GST_CLOCK_TIME_IS_VALID(self->video_t0))
        return 0;
    a0 = g_array_index(self->asamples, SrAudioSample, 0).pts;
    return a0 > self->video_t0 ? a0 - self->video_t0 : 0;
}

/* End of the audio track from the first video frame, ns; needs a packet. */
static GstClockTime audio_end(const SrMux *self)
{
    guint n = self->asamples->len;
    return audio_offset(self) + audio_rel(self, n - 1) + audio_last_dur(self);
}

static guint32 ns_to_ms(GstClockTime t)
{
    return (guint32)gst_util_uint64_scale_round(t, 1, GST_MSECOND);
}

/* OpusHead (RFC 7845 5.1, little-endian) fields. */
static guint8 opus_head_u8(const SrMux *self, guint off, guint8 dflt)
{
    guint8 v = dflt;
    if (self->acodec_data && gst_buffer_get_size(self->acodec_data) > off)
        gst_buffer_extract(self->acodec_data, off, &v, 1);
    return v;
}

static guint32 opus_head_le(const SrMux *self, guint off, guint n)
{
    guint32 v = 0;
    for (guint i = 0; i < n; i++)
        v |= (guint32)opus_head_u8(self, off + i, 0) << (8 * i);
    return v;
}

/* ---------- MP4 ---------- */

static void mp4_put_tkhd(GByteArray *b, guint32 track_id, guint32 duration_ms, gboolean audio,
                         guint width, guint height)
{
    guint tkhd = ba_box_begin(b, "tkhd");
    ba_u32(b, 0x00000007);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, track_id);
    ba_u32(b, 0);
    ba_u32(b, duration_ms);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u16(b, 0);
    ba_u16(b, 0);
    ba_u16(b, audio ? 0x0100 : 0);
    ba_u16(b, 0);
    ba_u32(b, 0x00010000);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0x00010000);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0x40000000);
    ba_u32(b, (guint32)width << 16);
    ba_u32(b, (guint32)height << 16);
    ba_box_size(b, tkhd);
}

static void mp4_put_mdhd_hdlr(GByteArray *b, guint32 timescale, guint32 duration, const char *type)
{
    guint mdhd = ba_box_begin(b, "mdhd");
    guint hdlr;
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, timescale);
    ba_u32(b, duration);
    ba_u32(b, 0x55c40000);
    ba_box_size(b, mdhd);

    hdlr = ba_box_begin(b, "hdlr");
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_fourcc(b, type);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u8(b, 0);
    ba_box_size(b, hdlr);
}

static void mp4_put_dinf(GByteArray *b)
{
    guint dinf = ba_box_begin(b, "dinf");
    guint dref = ba_box_begin(b, "dref");
    guint url;
    ba_u32(b, 0);
    ba_u32(b, 1);
    url = ba_box_begin(b, "url ");
    ba_u32(b, 0x00000001);
    ba_box_size(b, url);
    ba_box_size(b, dref);
    ba_box_size(b, dinf);
}

/* One chunk holding every sample of the track. */
static void mp4_put_stsc_stco(GByteArray *b, guint32 samples, guint32 chunk_off)
{
    guint stsc = ba_box_begin(b, "stsc");
    guint stco;
    ba_u32(b, 0);
    ba_u32(b, 1);
    ba_u32(b, 1);
    ba_u32(b, samples ? samples : 1);
    ba_u32(b, 1);
    ba_box_size(b, stsc);

    stco = ba_box_begin(b, "stco");
    ba_u32(b, 0);
    ba_u32(b, 1);
    ba_u32(b, chunk_off);
    ba_box_size(b, stco);
}

static void mp4_put_video_trak(GByteArray *b, SrMux *self, guint32 track_id, guint32 chunk_off)
{
    guint32 n = self->samples->len;
    guint32 i, key_count = 0;
    guint trak, mdia, minf, vmhd, stbl, stsd, stts, stsz, stss;

    trak = ba_box_begin(b, "trak");
    mp4_put_tkhd(b, track_id, (guint32)sample_ms(self, n), FALSE, self->width ? self->width : 160,
                 self->height ? self->height : 120);
    mdia = ba_box_begin(b, "mdia");
    /* Media timescale = framerate numerator, so each sample lasts exactly
     * fps_d ticks. */
    mp4_put_mdhd_hdlr(b, self->fps_n, n * self->fps_d, "vide");
    minf = ba_box_begin(b, "minf");
    vmhd = ba_box_begin(b, "vmhd");
    ba_u32(b, 0x00000001);
    ba_u16(b, 0);
    ba_u16(b, 0);
    ba_u16(b, 0);
    ba_u16(b, 0);
    ba_box_size(b, vmhd);
    mp4_put_dinf(b);

    stbl = ba_box_begin(b, "stbl");
    stsd = ba_box_begin(b, "stsd");
    ba_u32(b, 0);
    ba_u32(b, 1);
    mp4_put_avc1(b, self);
    ba_box_size(b, stsd);

    stts = ba_box_begin(b, "stts");
    ba_u32(b, 0);
    ba_u32(b, 1);
    ba_u32(b, n);
    ba_u32(b, self->fps_d);
    ba_box_size(b, stts);

    stsz = ba_box_begin(b, "stsz");
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, n);
    for (i = 0; i < n; i++)
        ba_u32(b, g_array_index(self->samples, SrSample, i).size);
    ba_box_size(b, stsz);
    mp4_put_stsc_stco(b, n, chunk_off);

    for (i = 0; i < n; i++) {
        if (!(g_array_index(self->samples, SrSample, i).flags & GST_BUFFER_FLAG_DELTA_UNIT))
            key_count++;
    }
    if (!key_count && n)
        key_count = 1;
    stss = ba_box_begin(b, "stss");
    ba_u32(b, 0);
    ba_u32(b, key_count);
    if (n && key_count == 1 &&
        (g_array_index(self->samples, SrSample, 0).flags & GST_BUFFER_FLAG_DELTA_UNIT))
        ba_u32(b, 1);
    else {
        for (i = 0; i < n; i++) {
            if (!(g_array_index(self->samples, SrSample, i).flags & GST_BUFFER_FLAG_DELTA_UNIT))
                ba_u32(b, i + 1);
        }
    }
    ba_box_size(b, stss);

    ba_box_size(b, stbl);
    ba_box_size(b, minf);
    ba_box_size(b, mdia);
    ba_box_size(b, trak);
}

/* ISO/IEC 14496-1 descriptor: tag, 4-byte expandable size, body. */
static void mp4_put_descr(GByteArray *b, guint8 tag, const GByteArray *body)
{
    guint32 n = body->len;
    ba_u8(b, tag);
    ba_u8(b, (guint8)(0x80 | ((n >> 21) & 0x7f)));
    ba_u8(b, (guint8)(0x80 | ((n >> 14) & 0x7f)));
    ba_u8(b, (guint8)(0x80 | ((n >> 7) & 0x7f)));
    ba_u8(b, (guint8)(n & 0x7f));
    ba_bytes(b, body->data, body->len);
}

/* 'esds' (ISO/IEC 14496-14): MPEG-4 audio with its AudioSpecificConfig. */
static void mp4_put_esds(GByteArray *b, SrMux *self)
{
    guint esds = ba_box_begin(b, "esds");
    GByteArray *dsi = g_byte_array_new(), *dcd = g_byte_array_new(), *es = g_byte_array_new();
    GByteArray *sl = g_byte_array_new();
    GstMapInfo map;
    ba_u32(b, 0);
    if (gst_buffer_map(self->acodec_data, &map, GST_MAP_READ)) {
        ba_bytes(dsi, map.data, map.size);
        gst_buffer_unmap(self->acodec_data, &map);
    }
    ba_u8(dcd, 0x40); /* objectTypeIndication: Audio ISO/IEC 14496-3 */
    ba_u8(dcd, 0x15); /* streamType audio (5) << 2 | reserved 1 */
    ba_u8(dcd, 0);
    ba_u16(dcd, 0); /* bufferSizeDB */
    ba_u32(dcd, 0); /* maxBitrate */
    ba_u32(dcd, 0); /* avgBitrate */
    mp4_put_descr(dcd, 0x05, dsi);
    ba_u16(es, 0); /* ES_ID */
    ba_u8(es, 0);  /* flags */
    mp4_put_descr(es, 0x04, dcd);
    ba_u8(sl, 0x02); /* SLConfigDescriptor predefined: MP4 */
    mp4_put_descr(es, 0x06, sl);
    mp4_put_descr(b, 0x03, es);
    g_byte_array_unref(dsi);
    g_byte_array_unref(dcd);
    g_byte_array_unref(es);
    g_byte_array_unref(sl);
    ba_box_size(b, esds);
}

/* 'dOps' (Opus in ISOBMFF, 4.3.2): the OpusHead fields, big-endian. */
static void mp4_put_dops(GByteArray *b, SrMux *self)
{
    guint dops = ba_box_begin(b, "dOps");
    guint8 family = opus_head_u8(self, 18, 0);
    ba_u8(b, 0);
    ba_u8(b, (guint8)self->achannels);
    ba_u16(b, (guint16)opus_head_le(self, 10, 2));
    ba_u32(b, opus_head_le(self, 12, 4));
    ba_u16(b, (guint16)opus_head_le(self, 16, 2));
    ba_u8(b, family);
    if (family) {
        ba_u8(b, opus_head_u8(self, 19, 1));
        ba_u8(b, opus_head_u8(self, 20, 0));
        for (guint c = 0; c < self->achannels; c++)
            ba_u8(b, opus_head_u8(self, 21 + c, (guint8)c));
    }
    ba_box_size(b, dops);
}

static void mp4_put_audio_entry(GByteArray *b, SrMux *self)
{
    static const char *const fourcc[] = {"mp4a", "mp4a", "Opus", "sowt"};
    guint entry = ba_box_begin(b, fourcc[self->acodec]);
    guint8 reserved6[6] = {0};
    guint32 rate = self->acodec == SR_AUDIO_OPUS ? 48000 : self->arate;
    g_byte_array_append(b, reserved6, 6);
    ba_u16(b, 1);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u16(b, (guint16)self->achannels);
    ba_u16(b, 16);
    ba_u16(b, 0);
    ba_u16(b, 0);
    ba_u32(b, rate <= 0xffff ? rate << 16 : 0);
    if (self->acodec == SR_AUDIO_AAC)
        mp4_put_esds(b, self);
    else if (self->acodec == SR_AUDIO_OPUS)
        mp4_put_dops(b, self);
    ba_box_size(b, entry);
}

static void mp4_put_audio_trak(GByteArray *b, SrMux *self, guint32 track_id, guint32 chunk_off)
{
    const gboolean pcm = self->acodec == SR_AUDIO_PCM;
    const guint32 timescale = self->acodec == SR_AUDIO_OPUS ? 48000 : self->arate;
    const guint32 frame_bytes = 2u * self->achannels;
    guint32 n = self->asamples->len;
    GstClockTime offset = audio_offset(self);
    GstClockTime span = audio_end(self) - offset;
    guint32 media_duration = 0, stts_count = 0, i;
    guint trak, edts, elst, mdia, minf, smhd, stbl, stsd, stts, stsz;
    guint stts_count_at;

    trak = ba_box_begin(b, "trak");
    mp4_put_tkhd(b, track_id, ns_to_ms(offset + span), TRUE, 0, 0);
    if (offset) {
        /* An empty edit puts the audio offset after the first video frame. */
        edts = ba_box_begin(b, "edts");
        elst = ba_box_begin(b, "elst");
        ba_u32(b, 0);
        ba_u32(b, 2);
        ba_u32(b, ns_to_ms(offset));
        ba_u32(b, 0xffffffffu);
        ba_u32(b, 0x00010000);
        ba_u32(b, ns_to_ms(span));
        ba_u32(b, 0);
        ba_u32(b, 0x00010000);
        ba_box_size(b, elst);
        ba_box_size(b, edts);
    }
    mdia = ba_box_begin(b, "mdia");
    if (pcm)
        media_duration = self->amdat->len / frame_bytes;
    else
        media_duration = (guint32)gst_util_uint64_scale_round(span, timescale, GST_SECOND);
    mp4_put_mdhd_hdlr(b, timescale, media_duration, "soun");
    minf = ba_box_begin(b, "minf");
    smhd = ba_box_begin(b, "smhd");
    ba_u32(b, 0);
    ba_u16(b, 0);
    ba_u16(b, 0);
    ba_box_size(b, smhd);
    mp4_put_dinf(b);

    stbl = ba_box_begin(b, "stbl");
    stsd = ba_box_begin(b, "stsd");
    ba_u32(b, 0);
    ba_u32(b, 1);
    mp4_put_audio_entry(b, self);
    ba_box_size(b, stsd);

    stts = ba_box_begin(b, "stts");
    ba_u32(b, 0);
    stts_count_at = b->len;
    ba_u32(b, 0);
    if (pcm) {
        /* An ISO PCM sample is one frame of every channel, 1/rate long. */
        ba_u32(b, media_duration);
        ba_u32(b, 1);
        stts_count = 1;
    }
    else {
        /* Run-length deltas between packet starts in media ticks. */
        guint64 prev = 0, run_delta = 0;
        guint32 run = 0;
        for (i = 0; i < n; i++) {
            guint64 end = i + 1 < n ? gst_util_uint64_scale_round(audio_rel(self, i + 1), timescale,
                                                                  GST_SECOND)
                                    : media_duration;
            guint64 delta = end > prev ? end - prev : 0;
            if (run && delta != run_delta) {
                ba_u32(b, run);
                ba_u32(b, (guint32)run_delta);
                stts_count++;
                run = 0;
            }
            run_delta = delta;
            run++;
            prev = end;
        }
        if (run) {
            ba_u32(b, run);
            ba_u32(b, (guint32)run_delta);
            stts_count++;
        }
    }
    b->data[stts_count_at + 0] = (guint8)(stts_count >> 24);
    b->data[stts_count_at + 1] = (guint8)(stts_count >> 16);
    b->data[stts_count_at + 2] = (guint8)(stts_count >> 8);
    b->data[stts_count_at + 3] = (guint8)stts_count;
    ba_box_size(b, stts);

    stsz = ba_box_begin(b, "stsz");
    ba_u32(b, 0);
    if (pcm) {
        ba_u32(b, frame_bytes);
        ba_u32(b, media_duration);
    }
    else {
        ba_u32(b, 0);
        ba_u32(b, n);
        for (i = 0; i < n; i++)
            ba_u32(b, g_array_index(self->asamples, SrAudioSample, i).size);
    }
    ba_box_size(b, stsz);
    mp4_put_stsc_stco(b, pcm ? media_duration : n, chunk_off);

    ba_box_size(b, stbl);
    ba_box_size(b, minf);
    ba_box_size(b, mdia);
    ba_box_size(b, trak);
}

static GByteArray *build_mp4(SrMux *self)
{
    GByteArray *b = g_byte_array_new();
    const gboolean video = self->samples->len > 0, audio = self->asamples->len > 0;
    guint moov, mvhd, mdat_off;
    guint32 ftyp_size, chunk_off, movie_ms = 0, next_track = 1;

    mp4_put_ftyp(b);
    ftyp_size = b->len;

    /* mdat: the video chunk, then the audio chunk. */
    mdat_off = ba_box_begin(b, "mdat");
    ba_bytes(b, self->mdat->data, self->mdat->len);
    ba_bytes(b, self->amdat->data, self->amdat->len);
    ba_box_size(b, mdat_off);
    chunk_off = ftyp_size + 8;

    if (video)
        movie_ms = (guint32)sample_ms(self, self->samples->len);
    if (audio)
        movie_ms = MAX(movie_ms, ns_to_ms(audio_end(self)));

    moov = ba_box_begin(b, "moov");
    mvhd = ba_box_begin(b, "mvhd");
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 1000);
    ba_u32(b, movie_ms);
    ba_u32(b, 0x00010000);
    ba_u16(b, 0x0100);
    ba_u16(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0x00010000);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0x00010000);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0x40000000);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, (guint32)(video + audio + 1));
    ba_box_size(b, mvhd);

    if (video)
        mp4_put_video_trak(b, self, next_track++, chunk_off);
    if (audio)
        mp4_put_audio_trak(b, self, next_track, chunk_off + self->mdat->len);
    ba_box_size(b, moov);
    return b;
}

/* ---------- MKV ---------- */

static void ebml_elem_float(GByteArray *b, guint32 id, gfloat v)
{
    guint32 bits;
    guint8 d[4];
    memcpy(&bits, &v, 4);
    d[0] = (guint8)(bits >> 24);
    d[1] = (guint8)(bits >> 16);
    d[2] = (guint8)(bits >> 8);
    d[3] = (guint8)bits;
    ebml_elem_bytes(b, id, d, 4);
}

static void mkv_put_cluster(GByteArray *b, guint64 timecode, GByteArray *blocks)
{
    GByteArray *cluster = g_byte_array_new();
    ebml_elem_u(cluster, 0xE7, timecode);
    ba_bytes(cluster, blocks->data, blocks->len);
    ebml_elem_bytes(b, 0x1F43B675, cluster->data, cluster->len);
    g_byte_array_unref(cluster);
}

static void mkv_put_codec_private(GByteArray *entry, GstBuffer *data)
{
    GstMapInfo map;
    if (data && gst_buffer_map(data, &map, GST_MAP_READ)) {
        ebml_elem_bytes(entry, 0x63A2, map.data, map.size);
        gst_buffer_unmap(data, &map);
    }
}

static void mkv_put_video_entry(GByteArray *tracks, SrMux *self, guint64 number)
{
    GByteArray *entry = g_byte_array_new(), *video = g_byte_array_new();
    static const guint8 codec[] = "V_MPEG4/ISO/AVC";
    ebml_elem_u(video, 0xB0, self->width ? self->width : 160);
    ebml_elem_u(video, 0xBA, self->height ? self->height : 120);
    ebml_elem_u(entry, 0xD7, number);
    ebml_elem_u(entry, 0x73C5, number);
    ebml_elem_u(entry, 0x83, 1);
    ebml_elem_u(entry, 0x9C, 0);
    ebml_elem_bytes(entry, 0x86, codec, sizeof(codec) - 1);
    mkv_put_codec_private(entry, self->codec_data);
    ebml_elem_bytes(entry, 0xE0, video->data, video->len);
    ebml_elem_bytes(tracks, 0xAE, entry->data, entry->len);
    g_byte_array_unref(video);
    g_byte_array_unref(entry);
}

/* Matroska codec mappings: A_AAC (CodecPrivate AudioSpecificConfig),
 * A_OPUS (CodecPrivate OpusHead), A_PCM/INT/LIT (BitDepth). */
static void mkv_put_audio_entry(GByteArray *tracks, SrMux *self, guint64 number)
{
    static const char *const codec[] = {"", "A_AAC", "A_OPUS", "A_PCM/INT/LIT"};
    GByteArray *entry = g_byte_array_new(), *audio = g_byte_array_new();
    ebml_elem_float(audio, 0xB5, (gfloat)self->arate);
    ebml_elem_u(audio, 0x9F, self->achannels);
    if (self->acodec == SR_AUDIO_PCM)
        ebml_elem_u(audio, 0x6264, 16);
    ebml_elem_u(entry, 0xD7, number);
    ebml_elem_u(entry, 0x73C5, number);
    ebml_elem_u(entry, 0x83, 2);
    ebml_elem_u(entry, 0x9C, 0);
    ebml_elem_bytes(entry, 0x86, (const guint8 *)codec[self->acodec], strlen(codec[self->acodec]));
    mkv_put_codec_private(entry, self->acodec_data);
    ebml_elem_bytes(entry, 0xE1, audio->data, audio->len);
    ebml_elem_bytes(tracks, 0xAE, entry->data, entry->len);
    g_byte_array_unref(audio);
    g_byte_array_unref(entry);
}

static GByteArray *build_mkv(SrMux *self)
{
    GByteArray *b = g_byte_array_new();
    GByteArray *info, *tracks, *blocks;
    guint32 n = self->samples->len, na = self->asamples->len;
    guint64 vtrack = n ? 1 : 0, atrack = na ? vtrack + 1 : 0;
    gdouble dur_ms = 0;

    /* EBML header */
    ebml_id(b, 0x1A45DFA3);
    {
        GByteArray *hdr = g_byte_array_new();
        guint8 doctype[] = "matroska";
        ebml_elem_u(hdr, 0x4286, 1);
        ebml_elem_u(hdr, 0x42F7, 1);
        ebml_elem_u(hdr, 0x42F2, 4);
        ebml_elem_u(hdr, 0x42F3, 8);
        ebml_elem_bytes(hdr, 0x4282, doctype, 8);
        ebml_elem_u(hdr, 0x4287, 4);
        ebml_elem_u(hdr, 0x4285, 2);
        ebml_size(b, hdr->len);
        ba_bytes(b, hdr->data, hdr->len);
        g_byte_array_unref(hdr);
    }

    ebml_id(b, 0x18538067);
    ebml_size(b, 0x00FFFFFFFFFFFFFFULL);

    /* Duration: in TimecodeScale (ms) units, the longest track. */
    if (n)
        dur_ms = (gdouble)gst_util_uint64_scale(n * self->fps_d, 1000000, self->fps_n) / 1000.0;
    if (na)
        dur_ms = MAX(dur_ms, (gdouble)audio_end(self) / GST_MSECOND);
    info = g_byte_array_new();
    ebml_elem_u(info, 0x2AD7B1, 1000000);
    ebml_elem_float(info, 0x4489, (gfloat)dur_ms);
    ebml_elem_bytes(b, 0x1549A966, info->data, info->len);
    g_byte_array_unref(info);

    tracks = g_byte_array_new();
    if (vtrack)
        mkv_put_video_entry(tracks, self, vtrack);
    if (atrack)
        mkv_put_audio_entry(tracks, self, atrack);
    ebml_elem_bytes(b, 0x1654AE6B, tracks->data, tracks->len);
    g_byte_array_unref(tracks);

    /* Blocks of both tracks in time order. SimpleBlock timecodes are signed
     * 16-bit offsets from their Cluster's Timecode: start a new Cluster
     * before the offset would overflow. */
    blocks = g_byte_array_new();
    {
        guint32 vi = 0, ai = 0, voff = 0, aoff = 0;
        guint64 cluster_tc = 0;
        GstClockTime offset = audio_offset(self);
        while (vi < n || ai < na) {
            guint64 vt = vi < n ? sample_ms(self, vi) : G_MAXUINT64;
            guint64 at =
                ai < na ? gst_util_uint64_scale_round(offset + audio_rel(self, ai), 1, GST_MSECOND)
                        : G_MAXUINT64;
            gboolean is_video = vt <= at;
            guint64 t = is_video ? vt : at;
            const guint8 *data;
            guint32 size;
            guint8 flags;
            GByteArray *blk = g_byte_array_new();
            gint16 rel;
            if (is_video) {
                SrSample *s = &g_array_index(self->samples, SrSample, vi++);
                data = self->mdat->data + voff;
                size = s->size;
                voff += size;
                flags = (s->flags & GST_BUFFER_FLAG_DELTA_UNIT) ? 0x00 : 0x80;
            }
            else {
                SrAudioSample *s = &g_array_index(self->asamples, SrAudioSample, ai++);
                data = self->amdat->data + aoff;
                size = s->size;
                aoff += size;
                flags = 0x80;
            }
            if (blocks->len && t - cluster_tc > G_MAXINT16) {
                mkv_put_cluster(b, cluster_tc, blocks);
                g_byte_array_set_size(blocks, 0);
            }
            if (!blocks->len)
                cluster_tc = t;
            rel = (gint16)(t - cluster_tc);
            ba_u8(blk, (guint8)(0x80 | (is_video ? vtrack : atrack)));
            ba_u8(blk, (guint8)(rel >> 8));
            ba_u8(blk, (guint8)rel);
            ba_u8(blk, flags);
            ba_bytes(blk, data, size);
            ebml_elem_bytes(blocks, 0xA3, blk->data, blk->len);
            g_byte_array_unref(blk);
        }
        if (blocks->len)
            mkv_put_cluster(b, cluster_tc, blocks);
    }
    g_byte_array_unref(blocks);
    return b;
}

/* ---------- pads ---------- */

/* Ensures the file stream starts like any muxer output, also when only
 * the audio pad (whose events are not forwarded) fed the writer. */
static void sr_mux_src_preamble(SrMux *self)
{
    GstEvent *ev = gst_pad_get_sticky_event(self->src, GST_EVENT_STREAM_START, 0);
    if (ev) {
        gst_event_unref(ev);
        return;
    }
    gst_pad_push_event(self->src, gst_event_new_stream_start("nvdssr-mux"));
    {
        GstSegment seg;
        gst_segment_init(&seg, GST_FORMAT_BYTES);
        gst_pad_push_event(self->src, gst_event_new_segment(&seg));
    }
}

/* Writes the file once every requested track has ended. */
static GstFlowReturn sr_mux_emit(SrMux *self)
{
    GByteArray *file = NULL;
    GstFlowReturn ret = GST_FLOW_OK;

    g_mutex_lock(&self->lock);
    if (self->sent_file || (self->video && !self->video_eos) || (self->audio && !self->audio_eos)) {
        g_mutex_unlock(&self->lock);
        return GST_FLOW_OK;
    }
    self->sent_file = TRUE;
    GST_INFO_OBJECT(self, "emit samples=%u bytes=%u audio=%u bytes=%u", self->samples->len,
                    self->mdat->len, self->asamples->len, self->amdat->len);
    if (!gst_pad_is_linked(self->src)) {
        g_mutex_unlock(&self->lock);
        return GST_FLOW_OK;
    }
    if (self->samples->len || self->asamples->len)
        file = self->is_mkv ? build_mkv(self) : build_mp4(self);
    g_mutex_unlock(&self->lock);

    sr_mux_src_preamble(self);
    if (file) {
        GstBuffer *buf = gst_buffer_new_memdup(file->data, file->len);
        g_byte_array_unref(file);
        GST_BUFFER_PTS(buf) = 0;
        GST_BUFFER_DTS(buf) = 0;
        ret = gst_pad_push(self->src, buf);
    }
    gst_pad_push_event(self->src, gst_event_new_eos());
    return ret;
}

static GstFlowReturn sr_mux_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    SrMux *self = (SrMux *)parent;
    GstBuffer *avc;
    GstMapInfo map;
    SrSample sample;
    (void)pad;

    g_mutex_lock(&self->lock);
    avc = nal_to_avc(buf, &self->codec_data);
    gst_buffer_unref(buf);
    if (!avc) {
        g_mutex_unlock(&self->lock);
        return GST_FLOW_OK;
    }
    if (!gst_buffer_map(avc, &map, GST_MAP_READ)) {
        g_mutex_unlock(&self->lock);
        gst_buffer_unref(avc);
        return GST_FLOW_ERROR;
    }
    if (!self->samples->len)
        self->video_t0 = GST_BUFFER_PTS(avc);
    sample.size = (guint32)map.size;
    sample.flags = GST_BUFFER_FLAGS(avc);
    g_byte_array_append(self->mdat, map.data, (guint)map.size);
    gst_buffer_unmap(avc, &map);
    g_array_append_val(self->samples, sample);
    g_mutex_unlock(&self->lock);
    gst_buffer_unref(avc);
    return GST_FLOW_OK;
}

static GstFlowReturn sr_mux_audio_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    SrMux *self = (SrMux *)parent;
    SrAudioSample sample;
    GstMapInfo map;
    (void)pad;

    g_mutex_lock(&self->lock);
    if (self->acodec == SR_AUDIO_NONE) {
        g_mutex_unlock(&self->lock);
        gst_buffer_unref(buf);
        return GST_FLOW_NOT_NEGOTIATED;
    }
    if (!gst_buffer_map(buf, &map, GST_MAP_READ)) {
        g_mutex_unlock(&self->lock);
        gst_buffer_unref(buf);
        return GST_FLOW_ERROR;
    }
    sample.size = (guint32)map.size;
    sample.pts = GST_BUFFER_PTS(buf);
    sample.dur = GST_BUFFER_DURATION(buf);
    if (!GST_CLOCK_TIME_IS_VALID(sample.pts)) {
        /* No PTS: the packet follows the previous one. */
        guint n = self->asamples->len;
        sample.pts = 0;
        if (n) {
            const SrAudioSample *prev = &g_array_index(self->asamples, SrAudioSample, n - 1);
            sample.pts =
                prev->pts +
                (GST_CLOCK_TIME_IS_VALID(prev->dur) ? prev->dur : audio_default_dur(self, prev));
        }
    }
    g_byte_array_append(self->amdat, map.data, (guint)map.size);
    gst_buffer_unmap(buf, &map);
    g_array_append_val(self->asamples, sample);
    g_mutex_unlock(&self->lock);
    gst_buffer_unref(buf);
    return GST_FLOW_OK;
}

/* Stores the audio format of caps the pad accepted (template subset).
 * FALSE when a field the container needs is missing. */
static gboolean sr_mux_audio_caps(SrMux *self, GstCaps *caps)
{
    const GstStructure *st = gst_caps_get_structure(caps, 0);
    gint rate = 0, channels = 0;
    SrAudioCodec codec;
    GstBuffer *data = NULL;

    gst_structure_get_int(st, "rate", &rate);
    gst_structure_get_int(st, "channels", &channels);
    if (gst_structure_has_name(st, "audio/x-opus")) {
        const GValue *hdrs = gst_structure_get_value(st, "streamheader");
        codec = SR_AUDIO_OPUS;
        if (rate <= 0)
            rate = 48000;
        if (channels <= 0)
            channels = 2;
        if (hdrs && GST_VALUE_HOLDS_ARRAY(hdrs) && gst_value_array_get_size(hdrs) > 0) {
            const GValue *v = gst_value_array_get_value(hdrs, 0);
            GstBuffer *h = G_VALUE_HOLDS(v, GST_TYPE_BUFFER) ? gst_value_get_buffer(v) : NULL;
            if (h && gst_buffer_get_size(h) >= 19 && !gst_buffer_memcmp(h, 0, "OpusHead", 8))
                data = gst_buffer_ref(h);
        }
        if (!data) {
            /* RFC 7845 5.1 identification header, channel mapping family 0. */
            guint8 head[19] = {'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1};
            if (channels > 2)
                return FALSE;
            head[9] = (guint8)channels;
            head[12] = (guint8)rate;
            head[13] = (guint8)(rate >> 8);
            head[14] = (guint8)(rate >> 16);
            head[15] = (guint8)(rate >> 24);
            data = gst_buffer_new_memdup(head, sizeof head);
        }
    }
    else if (gst_structure_has_name(st, "audio/mpeg")) {
        const GValue *cd = gst_structure_get_value(st, "codec_data");
        codec = SR_AUDIO_AAC;
        if (!cd || !G_VALUE_HOLDS(cd, GST_TYPE_BUFFER))
            return FALSE;
        data = gst_buffer_ref(gst_value_get_buffer(cd));
    }
    else
        codec = SR_AUDIO_PCM;
    if (rate <= 0 || channels <= 0) {
        if (data)
            gst_buffer_unref(data);
        return FALSE;
    }
    g_mutex_lock(&self->lock);
    if (self->acodec_data)
        gst_buffer_unref(self->acodec_data);
    self->acodec_data = data;
    self->acodec = codec;
    self->arate = (guint)rate;
    self->achannels = (guint)channels;
    g_mutex_unlock(&self->lock);
    return TRUE;
}

/* Audio events are not forwarded: the file stream carries the video's, or
 * its own when there is no video. */
static gboolean sr_mux_audio_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    SrMux *self = (SrMux *)parent;
    gboolean ret = TRUE;
    (void)pad;
    switch (GST_EVENT_TYPE(event)) {
        case GST_EVENT_CAPS: {
            GstCaps *caps = NULL;
            gst_event_parse_caps(event, &caps);
            ret = caps && sr_mux_audio_caps(self, caps);
            break;
        }
        case GST_EVENT_EOS:
            g_mutex_lock(&self->lock);
            self->audio_eos = TRUE;
            g_mutex_unlock(&self->lock);
            ret = sr_mux_emit(self) != GST_FLOW_ERROR;
            break;
        case GST_EVENT_FLUSH_STOP:
            g_mutex_lock(&self->lock);
            sr_mux_drop_audio(self);
            g_mutex_unlock(&self->lock);
            break;
        default:
            break;
    }
    gst_event_unref(event);
    return ret;
}

static gboolean sr_mux_sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    SrMux *self = (SrMux *)parent;
    switch (GST_EVENT_TYPE(event)) {
        case GST_EVENT_CAPS: {
            GstCaps *caps = NULL;
            const GstStructure *st;
            gst_event_parse_caps(event, &caps);
            if (caps) {
                gint w = 0, h = 0, fn = 30, fd = 1;
                st = gst_caps_get_structure(caps, 0);
                g_mutex_lock(&self->lock);
                if (gst_structure_get_int(st, "width", &w) && w > 0)
                    self->width = (guint)w;
                if (gst_structure_get_int(st, "height", &h) && h > 0)
                    self->height = (guint)h;
                if (gst_structure_get_fraction(st, "framerate", &fn, &fd) && fn > 0 && fd > 0) {
                    self->fps_n = (guint)fn;
                    self->fps_d = (guint)fd;
                }
                {
                    const GValue *cd = gst_structure_get_value(st, "codec_data");
                    if (cd && G_VALUE_HOLDS(cd, GST_TYPE_BUFFER)) {
                        if (self->codec_data)
                            gst_buffer_unref(self->codec_data);
                        self->codec_data = gst_buffer_ref(gst_value_get_buffer(cd));
                    }
                }
                self->got_caps = TRUE;
                g_mutex_unlock(&self->lock);
            }
            break;
        }
        case GST_EVENT_EOS:
            /* Always forwarded, also with nothing recorded: the recorder
             * waits for the filesink EOS to reset, and a pipeline for its
             * sinks' EOS. */
            gst_event_unref(event);
            g_mutex_lock(&self->lock);
            self->video_eos = TRUE;
            GST_INFO_OBJECT(self, "EOS emit samples=%u", self->samples->len);
            g_mutex_unlock(&self->lock);
            return sr_mux_emit(self) != GST_FLOW_ERROR;
        case GST_EVENT_FLUSH_STOP:
            g_mutex_lock(&self->lock);
            sr_mux_drop_video(self);
            g_mutex_unlock(&self->lock);
            break;
        default:
            break;
    }
    return gst_pad_event_default(pad, parent, event);
}

static gboolean sr_mux_sink_query(GstPad *pad, GstObject *parent, GstQuery *query)
{
    (void)parent;
    switch (GST_QUERY_TYPE(query)) {
        case GST_QUERY_CAPS: {
            GstCaps *filter = NULL;
            GstCaps *caps = gst_pad_get_pad_template_caps(pad);
            GstCaps *result;
            gst_query_parse_caps(query, &filter);
            if (filter)
                result = gst_caps_intersect_full(caps, filter, GST_CAPS_INTERSECT_FIRST);
            else
                result = gst_caps_ref(caps);
            gst_caps_unref(caps);
            gst_query_set_caps_result(query, result);
            gst_caps_unref(result);
            return TRUE;
        }
        case GST_QUERY_ACCEPT_CAPS: {
            GstCaps *caps = NULL;
            GstCaps *templ = gst_pad_get_pad_template_caps(pad);
            gst_query_parse_accept_caps(query, &caps);
            gst_query_set_accept_caps_result(query, caps && gst_caps_is_subset(caps, templ));
            gst_caps_unref(templ);
            return TRUE;
        }
        default:
            return gst_pad_query_default(pad, parent, query);
    }
}

static GstPad *sr_mux_request_new_pad(GstElement *element, GstPadTemplate *templ, const gchar *name,
                                      const GstCaps *caps)
{
    SrMux *self = (SrMux *)element;
    GstPad *pad;
    const gchar *templ_name = GST_PAD_TEMPLATE_NAME_TEMPLATE(templ);
    (void)caps;

    if (g_str_has_prefix(templ_name, "video_")) {
        if (self->video)
            return NULL;
        pad = gst_pad_new_from_template(templ, name ? name : "video_0");
        gst_pad_set_chain_function(pad, sr_mux_chain);
        gst_pad_set_event_function(pad, sr_mux_sink_event);
        gst_pad_set_query_function(pad, sr_mux_sink_query);
        if (GST_STATE(element) >= GST_STATE_PAUSED)
            gst_pad_set_active(pad, TRUE);
        gst_element_add_pad(element, pad);
        self->video = pad;
        return pad;
    }
    if (self->audio)
        return NULL;
    pad = gst_pad_new_from_template(templ, name ? name : "audio_0");
    gst_pad_set_chain_function(pad, sr_mux_audio_chain);
    gst_pad_set_event_function(pad, sr_mux_audio_event);
    gst_pad_set_query_function(pad, sr_mux_sink_query);
    if (GST_STATE(element) >= GST_STATE_PAUSED)
        gst_pad_set_active(pad, TRUE);
    gst_element_add_pad(element, pad);
    self->audio = pad;
    return pad;
}

static void sr_mux_release_pad(GstElement *element, GstPad *pad)
{
    SrMux *self = (SrMux *)element;
    g_mutex_lock(&self->lock);
    if (pad == self->video)
        self->video = NULL;
    if (pad == self->audio)
        self->audio = NULL;
    g_mutex_unlock(&self->lock);
    gst_element_remove_pad(element, pad);
}

static GstStateChangeReturn sr_mux_change_state(GstElement *element, GstStateChange trans)
{
    SrMux *self = (SrMux *)element;
    if (trans == GST_STATE_CHANGE_PAUSED_TO_READY || trans == GST_STATE_CHANGE_READY_TO_NULL) {
        g_mutex_lock(&self->lock);
        sr_mux_reset(self);
        g_mutex_unlock(&self->lock);
    }
    return GST_ELEMENT_CLASS(g_type_class_peek_parent(GST_ELEMENT_GET_CLASS(element)))
        ->change_state(element, trans);
}

static void sr_mux_init_common(SrMux *self, gboolean mkv)
{
    sr_mux_ensure_debug();
    g_mutex_init(&self->lock);
    self->is_mkv = mkv;
    self->samples = g_array_new(FALSE, TRUE, sizeof(SrSample));
    self->mdat = g_byte_array_new();
    self->asamples = g_array_new(FALSE, TRUE, sizeof(SrAudioSample));
    self->amdat = g_byte_array_new();
    self->video_t0 = GST_CLOCK_TIME_NONE;
    self->fps_n = 30;
    self->fps_d = 1;
    self->src = gst_pad_new_from_static_template(&sr_src_template, "src");
    gst_element_add_pad(GST_ELEMENT(self), self->src);
}

static void sr_mux_finalize(GObject *obj)
{
    SrMux *self = (SrMux *)obj;
    sr_mux_reset(self);
    g_array_free(self->samples, TRUE);
    g_byte_array_unref(self->mdat);
    g_array_free(self->asamples, TRUE);
    g_byte_array_unref(self->amdat);
    if (self->acodec_data)
        gst_buffer_unref(self->acodec_data);
    g_mutex_clear(&self->lock);
    G_OBJECT_CLASS(g_type_class_peek_parent(G_OBJECT_GET_CLASS(obj)))->finalize(obj);
}

static void sr_mux_class_init_common(GstElementClass *klass, const char *longname)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    gobject_class->finalize = sr_mux_finalize;
    klass->request_new_pad = sr_mux_request_new_pad;
    klass->release_pad = sr_mux_release_pad;
    klass->change_state = sr_mux_change_state;
    gst_element_class_set_static_metadata(klass, longname, "Codec/Muxer",
                                          "Smart-record H.264 container fallback", "mainstream");
    gst_element_class_add_static_pad_template(klass, &sr_src_template);
    gst_element_class_add_static_pad_template(klass, &sr_video_template);
    gst_element_class_add_static_pad_template(klass, &sr_audio_template);
}

#define SR_MUX_DEFINE(Prefix, prefix, mkv, meta)                                                   \
    typedef SrMux Prefix;                                                                          \
    typedef SrMuxClass Prefix##Class;                                                              \
    static void prefix##_init(Prefix *self)                                                        \
    {                                                                                              \
        sr_mux_init_common(self, mkv);                                                             \
    }                                                                                              \
    static void prefix##_class_init(Prefix##Class *klass)                                          \
    {                                                                                              \
        sr_mux_class_init_common(GST_ELEMENT_CLASS(klass), meta);                                  \
    }                                                                                              \
    G_DEFINE_TYPE(Prefix, prefix, GST_TYPE_ELEMENT)

SR_MUX_DEFINE(GstNvDsSRMp4Mux, gst_nvdssr_mp4_mux, FALSE, "nvdssr MP4 mux");
SR_MUX_DEFINE(GstNvDsSRMkvMux, gst_nvdssr_mkv_mux, TRUE, "nvdssr MKV mux");

GstElement *gst_nvdssr_make_muxer(NvDsSRContainerType type, const gchar *name)
{
    sr_mux_ensure_debug();
    if (type == NVDSSR_CONTAINER_MKV) {
        if (have_factory("matroskamux"))
            return gst_element_factory_make("matroskamux", name);
        return g_object_new(gst_nvdssr_mkv_mux_get_type(), "name", name, NULL);
    }
    if (have_factory("qtmux"))
        return gst_element_factory_make("qtmux", name);
    if (have_factory("mp4mux"))
        return gst_element_factory_make("mp4mux", name);
    return g_object_new(gst_nvdssr_mp4_mux_get_type(), "name", name, NULL);
}
