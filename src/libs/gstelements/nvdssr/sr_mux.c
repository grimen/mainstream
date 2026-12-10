/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fallback H.264 container writers used when gst-plugins-good (qtmux /
 * matroskamux) is not installed. DS containerType still selects MP4 vs MKV.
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
    GstElement parent;
    GstPad *src;
    GstPad *video;
    GArray *samples;
    GByteArray *mdat;
    GstBuffer *codec_data;
    guint width;
    guint height;
    guint fps_n;
    guint fps_d;
    gboolean got_caps;
    gboolean sent_file;
    gboolean is_mkv;
} SrMux;

typedef struct {
    GstElementClass parent_class;
} SrMuxClass;

enum { SR_MUX_MP4, SR_MUX_MKV };

static GstStaticPadTemplate sr_src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static GstStaticPadTemplate sr_video_template = GST_STATIC_PAD_TEMPLATE(
    "video_%u", GST_PAD_SINK, GST_PAD_REQUEST, GST_STATIC_CAPS("video/x-h264"));

static GstStaticPadTemplate sr_audio_template =
    GST_STATIC_PAD_TEMPLATE("audio_%u", GST_PAD_SINK, GST_PAD_REQUEST, GST_STATIC_CAPS_ANY);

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
static void sr_mux_drop_samples(SrMux *self)
{
    if (self->samples)
        g_array_set_size(self->samples, 0);
    if (self->mdat)
        g_byte_array_set_size(self->mdat, 0);
    self->sent_file = FALSE;
}

static void sr_mux_reset(SrMux *self)
{
    sr_mux_drop_samples(self);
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

static GByteArray *build_mp4(SrMux *self)
{
    GByteArray *b = g_byte_array_new();
    guint moov, mvhd, trak, tkhd, mdia, mdhd, hdlr, minf, vmhd, dinf, dref, url;
    guint stbl, stsd, stts, stsc, stsz, stco, stss;
    guint32 n = self->samples->len;
    guint32 i;
    /* Media timescale = framerate numerator, so each sample lasts exactly
     * fps_d ticks; the movie timescale is ms. */
    guint32 duration_ms = (guint32)sample_ms(self, n);
    guint32 media_duration = n * self->fps_d;
    guint32 ftyp_size;
    guint32 mdat_off;
    guint32 chunk_off;
    guint32 key_count = 0;

    mp4_put_ftyp(b);
    ftyp_size = b->len;

    mdat_off = ba_box_begin(b, "mdat");
    ba_bytes(b, self->mdat->data, self->mdat->len);
    ba_box_size(b, mdat_off);
    chunk_off = ftyp_size + 8;

    moov = ba_box_begin(b, "moov");
    mvhd = ba_box_begin(b, "mvhd");
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 1000);
    ba_u32(b, duration_ms);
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
    ba_u32(b, 2);
    ba_box_size(b, mvhd);

    trak = ba_box_begin(b, "trak");
    tkhd = ba_box_begin(b, "tkhd");
    ba_u32(b, 0x00000007);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 1);
    ba_u32(b, 0);
    ba_u32(b, duration_ms);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u16(b, 0);
    ba_u16(b, 0);
    ba_u16(b, 0);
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
    ba_u32(b, (guint32)(self->width ? self->width : 160) << 16);
    ba_u32(b, (guint32)(self->height ? self->height : 120) << 16);
    ba_box_size(b, tkhd);

    mdia = ba_box_begin(b, "mdia");
    mdhd = ba_box_begin(b, "mdhd");
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, self->fps_n);
    ba_u32(b, media_duration);
    ba_u32(b, 0x55c40000);
    ba_box_size(b, mdhd);

    hdlr = ba_box_begin(b, "hdlr");
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_fourcc(b, "vide");
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u8(b, 0);
    ba_box_size(b, hdlr);

    minf = ba_box_begin(b, "minf");
    vmhd = ba_box_begin(b, "vmhd");
    ba_u32(b, 0x00000001);
    ba_u16(b, 0);
    ba_u16(b, 0);
    ba_u16(b, 0);
    ba_u16(b, 0);
    ba_box_size(b, vmhd);

    dinf = ba_box_begin(b, "dinf");
    dref = ba_box_begin(b, "dref");
    ba_u32(b, 0);
    ba_u32(b, 1);
    url = ba_box_begin(b, "url ");
    ba_u32(b, 0x00000001);
    ba_box_size(b, url);
    ba_box_size(b, dref);
    ba_box_size(b, dinf);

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

    stsc = ba_box_begin(b, "stsc");
    ba_u32(b, 0);
    ba_u32(b, 1);
    ba_u32(b, 1);
    ba_u32(b, n ? n : 1);
    ba_u32(b, 1);
    ba_box_size(b, stsc);

    stsz = ba_box_begin(b, "stsz");
    ba_u32(b, 0);
    ba_u32(b, 0);
    ba_u32(b, n);
    for (i = 0; i < n; i++)
        ba_u32(b, g_array_index(self->samples, SrSample, i).size);
    ba_box_size(b, stsz);

    stco = ba_box_begin(b, "stco");
    ba_u32(b, 0);
    ba_u32(b, 1);
    ba_u32(b, chunk_off);
    ba_box_size(b, stco);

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
    ba_box_size(b, moov);
    return b;
}

static void mkv_put_cluster(GByteArray *b, guint64 timecode, GByteArray *blocks)
{
    GByteArray *cluster = g_byte_array_new();
    ebml_elem_u(cluster, 0xE7, timecode);
    ba_bytes(cluster, blocks->data, blocks->len);
    ebml_elem_bytes(b, 0x1F43B675, cluster->data, cluster->len);
    g_byte_array_unref(cluster);
}

static GByteArray *build_mkv(SrMux *self)
{
    GByteArray *b = g_byte_array_new();
    GByteArray *info, *tracks, *entry, *video, *blocks, *priv;
    guint32 n = self->samples->len;
    guint32 i;
    guint8 codec[] = "V_MPEG4/ISO/AVC";
    GstMapInfo map;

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

    info = g_byte_array_new();
    ebml_elem_u(info, 0x2AD7B1, 1000000);
    {
        /* Duration: big-endian IEEE 754 float, in TimecodeScale (ms) units. */
        gfloat dur = (gfloat)gst_util_uint64_scale(n * self->fps_d, 1000000, self->fps_n) / 1000.0f;
        guint32 bits;
        memcpy(&bits, &dur, 4);
        {
            guint8 d[4] = {(guint8)(bits >> 24), (guint8)(bits >> 16), (guint8)(bits >> 8),
                           (guint8)bits};
            ebml_elem_bytes(info, 0x4489, d, 4);
        }
    }
    ebml_elem_bytes(b, 0x1549A966, info->data, info->len);
    g_byte_array_unref(info);

    video = g_byte_array_new();
    ebml_elem_u(video, 0xB0, self->width ? self->width : 160);
    ebml_elem_u(video, 0xBA, self->height ? self->height : 120);
    entry = g_byte_array_new();
    ebml_elem_u(entry, 0xD7, 1);
    ebml_elem_u(entry, 0x73C5, 1);
    ebml_elem_u(entry, 0x83, 1);
    ebml_elem_u(entry, 0x9C, 0);
    ebml_elem_bytes(entry, 0x86, codec, sizeof(codec) - 1);
    if (self->codec_data && gst_buffer_map(self->codec_data, &map, GST_MAP_READ)) {
        priv = g_byte_array_new();
        ba_bytes(priv, map.data, map.size);
        ebml_elem_bytes(entry, 0x63A2, priv->data, priv->len);
        g_byte_array_unref(priv);
        gst_buffer_unmap(self->codec_data, &map);
    }
    ebml_elem_bytes(entry, 0xE0, video->data, video->len);
    g_byte_array_unref(video);
    tracks = g_byte_array_new();
    ebml_elem_bytes(tracks, 0xAE, entry->data, entry->len);
    g_byte_array_unref(entry);
    ebml_elem_bytes(b, 0x1654AE6B, tracks->data, tracks->len);
    g_byte_array_unref(tracks);

    /* SimpleBlock timecodes are signed 16-bit offsets from their Cluster's
     * Timecode: start a new Cluster before the offset would overflow. */
    blocks = g_byte_array_new();
    {
        guint32 off = 0;
        guint64 cluster_tc = 0;
        for (i = 0; i < n; i++) {
            SrSample *s = &g_array_index(self->samples, SrSample, i);
            guint64 t = sample_ms(self, i);
            GByteArray *blk = g_byte_array_new();
            gint16 rel;
            guint8 flags = (s->flags & GST_BUFFER_FLAG_DELTA_UNIT) ? 0x00 : 0x80;
            if (blocks->len && t - cluster_tc > G_MAXINT16) {
                mkv_put_cluster(b, cluster_tc, blocks);
                g_byte_array_set_size(blocks, 0);
            }
            if (!blocks->len)
                cluster_tc = t;
            rel = (gint16)(t - cluster_tc);
            ba_u8(blk, 0x81);
            ba_u8(blk, (guint8)(rel >> 8));
            ba_u8(blk, (guint8)rel);
            ba_u8(blk, flags);
            ba_bytes(blk, self->mdat->data + off, s->size);
            ebml_elem_bytes(blocks, 0xA3, blk->data, blk->len);
            g_byte_array_unref(blk);
            off += s->size;
        }
        if (blocks->len)
            mkv_put_cluster(b, cluster_tc, blocks);
    }
    g_byte_array_unref(blocks);
    return b;
}

static GstFlowReturn sr_mux_emit(SrMux *self)
{
    GByteArray *file;
    GstBuffer *buf;
    GstFlowReturn ret;

    if (self->sent_file)
        return GST_FLOW_OK;
    self->sent_file = TRUE;
    GST_INFO_OBJECT(self, "emit samples=%u bytes=%u", self->samples->len,
                    self->mdat ? self->mdat->len : 0);
    if (!self->src || !gst_pad_is_linked(self->src))
        return GST_FLOW_OK;
    if (!self->samples->len) {
        gst_pad_push_event(self->src, gst_event_new_eos());
        return GST_FLOW_OK;
    }
    file = self->is_mkv ? build_mkv(self) : build_mp4(self);
    buf = gst_buffer_new_memdup(file->data, file->len);
    g_byte_array_unref(file);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DTS(buf) = 0;
    ret = gst_pad_push(self->src, buf);
    self->sent_file = TRUE;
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

    avc = nal_to_avc(buf, &self->codec_data);
    gst_buffer_unref(buf);
    if (!avc)
        return GST_FLOW_OK;
    if (!gst_buffer_map(avc, &map, GST_MAP_READ)) {
        gst_buffer_unref(avc);
        return GST_FLOW_ERROR;
    }
    sample.size = (guint32)map.size;
    sample.flags = GST_BUFFER_FLAGS(avc);
    g_byte_array_append(self->mdat, map.data, (guint)map.size);
    gst_buffer_unmap(avc, &map);
    g_array_append_val(self->samples, sample);
    gst_buffer_unref(avc);
    return GST_FLOW_OK;
}

static GstFlowReturn sr_mux_audio_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    (void)pad;
    (void)parent;
    gst_buffer_unref(buf);
    return GST_FLOW_OK;
}

/* Audio is not written; its events must not reach the file stream either. */
static gboolean sr_mux_audio_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    (void)pad;
    (void)parent;
    gst_event_unref(event);
    return TRUE;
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
            }
            break;
        }
        case GST_EVENT_EOS:
            /* Always forwarded, also with nothing recorded: the recorder
             * waits for the filesink EOS to reset, and a pipeline for its
             * sinks' EOS. */
            gst_event_unref(event);
            GST_INFO_OBJECT(self, "EOS emit samples=%u", self->samples->len);
            return sr_mux_emit(self) != GST_FLOW_ERROR;
        case GST_EVENT_FLUSH_STOP:
            sr_mux_drop_samples(self);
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
    pad = gst_pad_new_from_template(templ, name ? name : "audio_0");
    gst_pad_set_chain_function(pad, sr_mux_audio_chain);
    gst_pad_set_event_function(pad, sr_mux_audio_event);
    gst_element_add_pad(element, pad);
    return pad;
}

static void sr_mux_release_pad(GstElement *element, GstPad *pad)
{
    SrMux *self = (SrMux *)element;
    if (pad == self->video)
        self->video = NULL;
    gst_element_remove_pad(element, pad);
}

static GstStateChangeReturn sr_mux_change_state(GstElement *element, GstStateChange trans)
{
    SrMux *self = (SrMux *)element;
    if (trans == GST_STATE_CHANGE_PAUSED_TO_READY || trans == GST_STATE_CHANGE_READY_TO_NULL)
        sr_mux_reset(self);
    return GST_ELEMENT_CLASS(g_type_class_peek_parent(GST_ELEMENT_GET_CLASS(element)))
        ->change_state(element, trans);
}

static void sr_mux_init_common(SrMux *self, gboolean mkv)
{
    sr_mux_ensure_debug();
    self->is_mkv = mkv;
    self->samples = g_array_new(FALSE, TRUE, sizeof(SrSample));
    self->mdat = g_byte_array_new();
    self->fps_n = 30;
    self->fps_d = 1;
    self->src = gst_pad_new_from_static_template(&sr_src_template, "src");
    gst_element_add_pad(GST_ELEMENT(self), self->src);
}

static void sr_mux_finalize(GObject *obj)
{
    SrMux *self = (SrMux *)obj;
    sr_mux_reset(self);
    if (self->samples)
        g_array_free(self->samples, TRUE);
    if (self->mdat)
        g_byte_array_unref(self->mdat);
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
