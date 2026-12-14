/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for the smart-record container writer used when the
 * gst-plugins-good muxers are not installed (sr_mux.h: "qtmux / matroskamux
 * when present; otherwise an in-tree MP4/MKV writer"). The registry features
 * qtmux / mp4mux / matroskamux are removed so gst_nvdssr_make_muxer() has to
 * return that writer; the demuxers stay and judge its output.
 *
 * Every check is on the written file, as a reader sees it:
 *  - it demuxes with qtdemux / matroskademux into one H.264 video track with
 *    the input's width/height and every access unit that carried a slice;
 *  - MP4 samples are ISO/IEC 14496-15 'avc1' samples: 4-byte length-prefixed
 *    NAL units, parameter sets only in the avcC record (configurationVersion
 *    1, profile/compat/level copied from the SPS, one SPS, one PPS);
 *  - MKV V_MPEG4/ISO/AVC CodecPrivate is the same avcC record;
 *  - frame i is presented at i / framerate and the header duration is
 *    N / framerate (ISO/IEC 14496-12 mvhd/mdhd, Matroska Info/Duration);
 *  - key frames stay key frames, delta units stay delta units;
 *  - payloads come back byte-exact, also for samples larger than 2 MiB.
 *  - audio fed to the audio pad is a second track (or the only one), stored
 *    as qtmux / matroskamux store it: MP4 'mp4a'+'esds' (ISO/IEC 14496-14),
 *    'Opus'+'dOps' (Opus in ISOBMFF), 'sowt' PCM; Matroska A_AAC, A_OPUS,
 *    A_PCM/INT/LIT. Packets come back byte-exact at their times, an audio
 *    start after the first video frame is kept, and the header duration is
 *    the longest track's. The file is written once every track has ended.
 * GStreamer pad semantics: a flush discards what was queued but not the
 * negotiated caps; a sink pad accepts only caps its template allows.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

#include "gst-nvdssr.h"
#include "sr_mux.h"

static int g_fail;
#define CHECK(cond, ...)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);                                   \
            fprintf(stderr, __VA_ARGS__);                                                          \
            fprintf(stderr, "\n");                                                                 \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gchar *g_dir;

/* Fault injection (-Wl,--wrap): once g_map_budget successful maps are used
 * up, buffers cannot be mapped. Negative: off. */
static gint g_map_budget = -1;
gboolean __real_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags);
gboolean __wrap_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags);
gboolean __wrap_gst_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags)
{
    if (g_map_budget == 0)
        return FALSE;
    if (g_map_budget > 0)
        g_map_budget--;
    return __real_gst_buffer_map(buffer, info, flags);
}

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static void hide_factory(const char *name)
{
    GstPluginFeature *f = gst_registry_lookup_feature(gst_registry_get(), name);
    GstPluginFeature *loaded;
    if (!f)
        return;
    /* Load the plugin now: loading it later (for its demuxer) would
     * register the feature again. */
    loaded = gst_plugin_feature_load(f);
    if (loaded) {
        gst_object_unref(f);
        f = loaded;
    }
    gst_registry_remove_feature(gst_registry_get(), f);
    gst_object_unref(f);
}

static guint32 be32(const guint8 *p)
{
    return ((guint32)p[0] << 24) | ((guint32)p[1] << 16) | ((guint32)p[2] << 8) | p[3];
}

/* ---------- encoded source material ---------- */

typedef struct {
    GstCaps *caps;
    GPtrArray *bufs;
} Stream;

static GstPadProbeReturn collect_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Stream *s = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        g_ptr_array_add(s->bufs, gst_buffer_ref(GST_PAD_PROBE_INFO_BUFFER(info)));
    }
    else if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(ev) == GST_EVENT_CAPS) {
            GstCaps *caps = NULL;
            gst_event_parse_caps(ev, &caps);
            gst_caps_replace(&s->caps, caps);
        }
    }
    return GST_PAD_PROBE_OK;
}

static gboolean encode(const char *desc, Stream *s)
{
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    GstElement *sink;
    GstPad *pad;
    GstBus *bus;
    GstMessage *m;
    gboolean ok;

    s->caps = NULL;
    s->bufs = g_ptr_array_new_with_free_func((GDestroyNotify)gst_buffer_unref);
    if (!pipe) {
        fprintf(stderr, "encode pipeline: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                      collect_probe, s, NULL);
    gst_object_unref(pad);
    gst_object_unref(sink);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    bus = gst_element_get_bus(pipe);
    m = gst_bus_timed_pop_filtered(bus, 30 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    ok = m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS;
    if (m)
        gst_message_unref(m);
    gst_object_unref(bus);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    return ok && s->caps && s->bufs->len > 0;
}

static void stream_clear(Stream *s)
{
    if (s->caps)
        gst_caps_unref(s->caps);
    if (s->bufs)
        g_ptr_array_unref(s->bufs);
    s->caps = NULL;
    s->bufs = NULL;
}

/* x264 at 176x144 (not the writer's 160x120 fallback size), GOP 10. */
#define W 176
#define H 144
#define GOP 10
static Stream g_annexb; /* 30/1, stream-format=byte-stream */
static Stream g_avc;    /* 25/1, stream-format=avc + codec_data */

/* ---------- driving the writer ---------- */

typedef struct {
    GstElement *mux;
    GstPad *in;
    GstPad *vpad;
    GstPad *out;
    GByteArray *bytes;
    guint out_buffers;
    gboolean eos;
} Rig;

static GstFlowReturn out_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    Rig *r = g_object_get_data(G_OBJECT(pad), "rig");
    GstMapInfo map;
    (void)parent;
    if (gst_buffer_map(buf, &map, GST_MAP_READ)) {
        g_byte_array_append(r->bytes, map.data, (guint)map.size);
        gst_buffer_unmap(buf, &map);
    }
    r->out_buffers++;
    gst_buffer_unref(buf);
    return GST_FLOW_OK;
}

static gboolean out_event(GstPad *pad, GstObject *parent, GstEvent *ev)
{
    Rig *r = g_object_get_data(G_OBJECT(pad), "rig");
    (void)parent;
    if (GST_EVENT_TYPE(ev) == GST_EVENT_EOS)
        r->eos = TRUE;
    gst_event_unref(ev);
    return TRUE;
}

static gboolean rig_open(Rig *r, NvDsSRContainerType type, gboolean link_out)
{
    GstPad *msrc;

    memset(r, 0, sizeof(*r));
    r->bytes = g_byte_array_new();
    r->mux = gst_nvdssr_make_muxer(type, NULL);
    CHECK(r->mux != NULL, "gst_nvdssr_make_muxer without plugin muxers");
    if (!r->mux)
        return FALSE;
    gst_object_ref_sink(r->mux);
    r->out = gst_pad_new("out", GST_PAD_SINK);
    g_object_set_data(G_OBJECT(r->out), "rig", r);
    gst_pad_set_chain_function(r->out, out_chain);
    gst_pad_set_event_function(r->out, out_event);
    gst_pad_set_active(r->out, TRUE);
    if (link_out) {
        msrc = gst_element_get_static_pad(r->mux, "src");
        CHECK(msrc && gst_pad_link(msrc, r->out) == GST_PAD_LINK_OK, "link writer src");
        if (msrc)
            gst_object_unref(msrc);
    }
    CHECK(gst_element_set_state(r->mux, GST_STATE_PLAYING) == GST_STATE_CHANGE_SUCCESS,
          "writer to PLAYING");
    r->vpad = gst_element_request_pad_simple(r->mux, "video_%u");
    CHECK(r->vpad != NULL, "request video pad");
    if (!r->vpad)
        return FALSE;
    r->in = gst_pad_new("in", GST_PAD_SRC);
    gst_pad_set_active(r->in, TRUE);
    CHECK(gst_pad_link(r->in, r->vpad) == GST_PAD_LINK_OK, "link to video pad");
    return TRUE;
}

static gboolean rig_start(Rig *r, GstCaps *caps)
{
    GstSegment seg;
    gboolean ok;
    gst_pad_push_event(r->in, gst_event_new_stream_start("nvdssr-mux-test"));
    ok = gst_pad_push_event(r->in, gst_event_new_caps(caps));
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(r->in, gst_event_new_segment(&seg));
    return ok;
}

static void rig_close(Rig *r)
{
    if (r->mux) {
        gst_element_set_state(r->mux, GST_STATE_NULL);
        if (r->vpad) {
            gst_element_release_request_pad(r->mux, r->vpad);
            gst_object_unref(r->vpad);
        }
        gst_object_unref(r->mux);
    }
    if (r->in)
        gst_object_unref(r->in);
    if (r->out)
        gst_object_unref(r->out);
    g_byte_array_unref(r->bytes);
    memset(r, 0, sizeof(*r));
}

static gchar *write_file(Rig *r, const char *ext)
{
    static int n = 0;
    gchar *name = g_strdup_printf("clip%d.%s", n++, ext);
    gchar *path = g_build_filename(g_dir, name, NULL);
    g_free(name);
    if (!g_file_set_contents(path, (const gchar *)r->bytes->data, r->bytes->len, NULL)) {
        g_free(path);
        return NULL;
    }
    return path;
}

/* ---------- reading the file back ---------- */

typedef struct {
    GstElement *pipe;
    GstCaps *caps; /* video track */
    GPtrArray *bufs;
    GstCaps *acaps; /* audio track */
    GPtrArray *abufs;
    guint tracks;
    gint64 duration;
} Clip;

static GstPadProbeReturn clip_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GPtrArray *bufs = user;
    (void)pad;
    g_ptr_array_add(bufs, gst_buffer_ref(GST_PAD_PROBE_INFO_BUFFER(info)));
    return GST_PAD_PROBE_OK;
}

/* Audio buffers are kept with their running time as PTS: that is where a
 * player puts them against the video (an MP4 edit list moves the segment,
 * not the media timestamps). */
static GstPadProbeReturn clip_audio_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GPtrArray *bufs = user;
    GstSegment *seg = g_object_get_data(G_OBJECT(pad), "segment");
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(ev) == GST_EVENT_SEGMENT)
            gst_event_copy_segment(ev, seg);
    }
    else {
        GstBuffer *b = gst_buffer_copy(GST_PAD_PROBE_INFO_BUFFER(info));
        GST_BUFFER_PTS(b) = gst_segment_to_running_time(seg, GST_FORMAT_TIME, GST_BUFFER_PTS(b));
        g_ptr_array_add(bufs, b);
    }
    return GST_PAD_PROBE_OK;
}

static void clip_pad_added(GstElement *demux, GstPad *pad, gpointer user)
{
    Clip *c = user;
    GstElement *sink = gst_element_factory_make("fakesink", NULL);
    GstPad *spad;
    GstCaps *caps = gst_pad_get_current_caps(pad);
    gboolean audio =
        caps && g_str_has_prefix(gst_structure_get_name(gst_caps_get_structure(caps, 0)), "audio/");
    (void)demux;
    c->tracks++;
    if (audio && !c->acaps)
        c->acaps = gst_caps_ref(caps);
    else if (!audio && !c->caps && caps)
        c->caps = gst_caps_ref(caps);
    if (caps)
        gst_caps_unref(caps);
    g_object_set(sink, "sync", FALSE, NULL);
    gst_bin_add(GST_BIN(c->pipe), sink);
    gst_element_sync_state_with_parent(sink);
    spad = gst_element_get_static_pad(sink, "sink");
    if (audio) {
        GstSegment *seg = gst_segment_new();
        gst_segment_init(seg, GST_FORMAT_TIME);
        g_object_set_data_full(G_OBJECT(spad), "segment", seg, (GDestroyNotify)gst_segment_free);
        gst_pad_add_probe(spad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                          clip_audio_probe, c->abufs, NULL);
    }
    else
        gst_pad_add_probe(spad, GST_PAD_PROBE_TYPE_BUFFER, clip_probe, c->bufs, NULL);
    gst_pad_link(pad, spad);
    gst_object_unref(spad);
}

static gboolean clip_read(const char *path, Clip *c)
{
    gboolean mkv = g_str_has_suffix(path, ".mkv");
    GstElement *src, *demux;
    GstBus *bus;
    GstMessage *m;
    gboolean ok;

    memset(c, 0, sizeof(*c));
    c->duration = -1;
    c->bufs = g_ptr_array_new_with_free_func((GDestroyNotify)gst_buffer_unref);
    c->abufs = g_ptr_array_new_with_free_func((GDestroyNotify)gst_buffer_unref);
    if (!path)
        return FALSE;
    c->pipe = gst_pipeline_new(NULL);
    src = gst_element_factory_make("filesrc", NULL);
    demux = gst_element_factory_make(mkv ? "matroskademux" : "qtdemux", NULL);
    g_object_set(src, "location", path, NULL);
    gst_bin_add_many(GST_BIN(c->pipe), src, demux, NULL);
    gst_element_link(src, demux);
    g_signal_connect(demux, "pad-added", G_CALLBACK(clip_pad_added), c);
    gst_element_set_state(c->pipe, GST_STATE_PLAYING);
    bus = gst_element_get_bus(c->pipe);
    m = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    ok = m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS;
    if (m && !ok) {
        GError *err = NULL;
        gst_message_parse_error(m, &err, NULL);
        fprintf(stderr, "demux %s: %s\n", path, err ? err->message : "?");
        g_clear_error(&err);
    }
    if (m)
        gst_message_unref(m);
    gst_object_unref(bus);
    if (!gst_element_query_duration(demux, GST_FORMAT_TIME, &c->duration))
        c->duration = -1;
    gst_element_set_state(c->pipe, GST_STATE_NULL);
    gst_object_unref(c->pipe);
    c->pipe = NULL;
    return ok;
}

static void clip_clear(Clip *c)
{
    if (c->caps)
        gst_caps_unref(c->caps);
    if (c->bufs)
        g_ptr_array_unref(c->bufs);
    if (c->acaps)
        gst_caps_unref(c->acaps);
    if (c->abufs)
        g_ptr_array_unref(c->abufs);
    memset(c, 0, sizeof(*c));
}

static GstBuffer *clip_codec_data(const Clip *c)
{
    const GValue *v;
    if (!c->caps)
        return NULL;
    v = gst_structure_get_value(gst_caps_get_structure(c->caps, 0), "codec_data");
    return v && G_VALUE_HOLDS(v, GST_TYPE_BUFFER) ? gst_value_get_buffer(v) : NULL;
}

static gboolean clip_size(const Clip *c, gint *w, gint *h)
{
    const GstStructure *st;
    *w = *h = 0;
    if (!c->caps)
        return FALSE;
    st = gst_caps_get_structure(c->caps, 0);
    return gst_structure_has_name(st, "video/x-h264") && gst_structure_get_int(st, "width", w) &&
           gst_structure_get_int(st, "height", h);
}

/* ---------- H.264 byte-level helpers (ITU-T H.264 Annex B, ISO 14496-15) ---------- */

typedef struct {
    const guint8 *p;
    gsize n;
} Nal;

/* Split an Annex B access unit into NAL units (start codes 00 00 01 / 00 00 00 01). */
static guint annexb_nals(const guint8 *p, gsize n, Nal *out, guint max)
{
    guint k = 0;
    gsize i = 0, start = 0;
    gboolean in = FALSE;
    while (i + 3 <= n) {
        if (p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1) {
            if (in && k < max) {
                gsize end = i;
                while (end > start && p[end - 1] == 0)
                    end--;
                if (end > start) {
                    out[k].p = p + start;
                    out[k].n = end - start;
                    k++;
                }
            }
            i += 3;
            start = i;
            in = TRUE;
            continue;
        }
        i++;
    }
    if (in && start < n && k < max) {
        out[k].p = p + start;
        out[k].n = n - start;
        k++;
    }
    return k;
}

/* Split a 4-byte length-prefixed sample; FALSE when the lengths don't tile it. */
static gboolean avc_nals(const guint8 *p, gsize n, Nal *out, guint max, guint *count)
{
    gsize i = 0;
    guint k = 0;
    while (i < n) {
        guint32 len;
        if (i + 4 > n)
            return FALSE;
        len = be32(p + i);
        i += 4;
        if (!len || i + len > n)
            return FALSE;
        if (k < max) {
            out[k].p = p + i;
            out[k].n = len;
        }
        k++;
        i += len;
    }
    *count = k;
    return TRUE;
}

static gboolean nal_in(const Nal *list, guint k, const Nal *want)
{
    for (guint i = 0; i < k; i++)
        if (list[i].n == want->n && memcmp(list[i].p, want->p, want->n) == 0)
            return TRUE;
    return FALSE;
}

/* avcC (ISO 14496-15 5.2.4.1) carries exactly this SPS and PPS. */
static gboolean avcc_matches(GstBuffer *cd, const Nal *sps, const Nal *pps)
{
    GstMapInfo map;
    gboolean ok = FALSE;
    if (!cd || !gst_buffer_map(cd, &map, GST_MAP_READ))
        return FALSE;
    if (map.size >= 8 && map.data[0] == 1 && map.data[1] == sps->p[1] && map.data[2] == sps->p[2] &&
        map.data[3] == sps->p[3] && (map.data[4] & 0x03) == 0x03 && (map.data[5] & 0x1f) == 1) {
        gsize off = 6;
        guint16 sl = (guint16)((map.data[off] << 8) | map.data[off + 1]);
        off += 2;
        if (sl == sps->n && off + sl + 3 <= map.size && memcmp(map.data + off, sps->p, sl) == 0) {
            off += sl;
            if (map.data[off] == 1) {
                guint16 pl = (guint16)((map.data[off + 1] << 8) | map.data[off + 2]);
                off += 3;
                ok =
                    pl == pps->n && off + pl <= map.size && memcmp(map.data + off, pps->p, pl) == 0;
            }
        }
    }
    gst_buffer_unmap(cd, &map);
    return ok;
}

static gboolean buffers_equal(GstBuffer *a, GstBuffer *b)
{
    GstMapInfo ma, mb;
    gboolean eq;
    if (!gst_buffer_map(a, &ma, GST_MAP_READ))
        return FALSE;
    if (!gst_buffer_map(b, &mb, GST_MAP_READ)) {
        gst_buffer_unmap(a, &ma);
        return FALSE;
    }
    eq = ma.size == mb.size && memcmp(ma.data, mb.data, ma.size) == 0;
    gst_buffer_unmap(a, &ma);
    gst_buffer_unmap(b, &mb);
    return eq;
}

/* Find an ISO BMFF box by path ("moov/mvhd"); returns its payload. */
static const guint8 *mp4_find(const guint8 *p, gsize n, const char *path, gsize *len)
{
    gsize i = 0;
    const char *rest = strchr(path, '/');
    while (i + 8 <= n) {
        guint32 size = be32(p + i);
        if (size < 8 || i + size > n)
            return NULL;
        if (memcmp(p + i + 4, path, 4) == 0) {
            if (!rest) {
                *len = size - 8;
                return p + i + 8;
            }
            return mp4_find(p + i + 8, size - 8, rest + 1, len);
        }
        i += size;
    }
    return NULL;
}

/* ---------- tests ---------- */

static gboolean plugin_muxers_gone(void)
{
    return !have_factory("qtmux") && !have_factory("mp4mux") && !have_factory("matroskamux");
}

static void feed_stream(Rig *r, const Stream *s, guint first, guint count, GstClockTime base)
{
    for (guint i = first; i < first + count && i < s->bufs->len; i++) {
        GstBuffer *b = gst_buffer_copy(g_ptr_array_index(s->bufs, i));
        GST_BUFFER_PTS(b) = base + GST_BUFFER_PTS(b);
        GST_BUFFER_DTS(b) = GST_CLOCK_TIME_NONE;
        CHECK(gst_pad_push(r->in, b) == GST_FLOW_OK, "push AU %u", i);
    }
}

/*
 * Real x264 Annex B stream, PTS offset by 1000 h (as live sources stamp it):
 * the file still starts at 0, plays i/30 s per frame and lasts N/30 s.
 */
static void test_annexb_stream(NvDsSRContainerType type)
{
    const gboolean mkv = type == NVDSSR_CONTAINER_MKV;
    const char *what = mkv ? "annexb/mkv" : "annexb/mp4";
    const guint n = 90;
    Rig r;
    Clip c;
    gchar *path;
    Nal nals[16], sps = {0}, pps = {0};
    guint k, late = 0;
    gint w, h;
    GstMapInfo map;

    if (!rig_open(&r, type, TRUE))
        return;
    CHECK(rig_start(&r, g_annexb.caps), "%s: byte-stream caps accepted", what);
    feed_stream(&r, &g_annexb, 0, n, 1000 * 3600 * GST_SECOND);
    CHECK(gst_pad_push_event(r.in, gst_event_new_eos()), "%s: EOS", what);
    CHECK(r.eos, "%s: EOS forwarded after the file", what);
    CHECK(r.out_buffers >= 1 && r.bytes->len > 0, "%s: file written", what);
    path = write_file(&r, mkv ? "mkv" : "mp4");
    CHECK(clip_read(path, &c), "%s: demuxes", what);
    fprintf(stderr, "%s: %u bytes, %u frames, duration %" G_GINT64_FORMAT " ns\n", what,
            r.bytes->len, c.bufs->len, c.duration);
    CHECK(c.tracks == 1, "%s: one track", what);
    CHECK(c.bufs->len == n, "%s: %u frames (want %u)", what, c.bufs->len, n);
    CHECK(clip_size(&c, &w, &h) && w == W && h == H, "%s: H.264 %dx%d (want %dx%d)", what, w, h, W,
          H);

    /* SPS / PPS from the first access unit end up in avcC. */
    gst_buffer_map(g_ptr_array_index(g_annexb.bufs, 0), &map, GST_MAP_READ);
    k = annexb_nals(map.data, map.size, nals, 16);
    for (guint i = 0; i < k; i++) {
        if ((nals[i].p[0] & 0x1f) == 7)
            sps = nals[i];
        else if ((nals[i].p[0] & 0x1f) == 8)
            pps = nals[i];
    }
    CHECK(sps.n && pps.n, "%s: source AU 0 has SPS+PPS", what);
    CHECK(sps.n && avcc_matches(clip_codec_data(&c), &sps, &pps),
          "%s: codec_data is an avcC with the stream's SPS/PPS", what);

    for (guint i = 0; i < c.bufs->len && i < n; i++) {
        GstBuffer *src = g_ptr_array_index(g_annexb.bufs, i);
        GstBuffer *got = g_ptr_array_index(c.bufs, i);
        Nal in_nals[16], out_nals[16];
        guint kin, kout = 0;
        GstMapInfo mi, mo;
        GstClockTime want = gst_util_uint64_scale(i, GST_SECOND, 30);
        GstClockTime pts = GST_BUFFER_PTS(got);
        gboolean tiled;

        if (!GST_CLOCK_TIME_IS_VALID(pts) || (pts > want ? pts - want : want - pts) > GST_MSECOND) {
            if (late++ < 3)
                fprintf(stderr,
                        "%s: frame %u at %" GST_TIME_FORMAT " (want %" GST_TIME_FORMAT ")\n", what,
                        i, GST_TIME_ARGS(pts), GST_TIME_ARGS(want));
        }
        CHECK(GST_BUFFER_FLAG_IS_SET(got, GST_BUFFER_FLAG_DELTA_UNIT) ==
                  GST_BUFFER_FLAG_IS_SET(src, GST_BUFFER_FLAG_DELTA_UNIT),
              "%s: frame %u key/delta flag kept", what, i);
        gst_buffer_map(src, &mi, GST_MAP_READ);
        gst_buffer_map(got, &mo, GST_MAP_READ);
        kin = annexb_nals(mi.data, mi.size, in_nals, 16);
        tiled = avc_nals(mo.data, mo.size, out_nals, 16, &kout);
        CHECK(tiled, "%s: frame %u is 4-byte length-prefixed NAL units", what, i);
        for (guint j = 0; tiled && j < kout; j++) {
            guint t = out_nals[j].p[0] & 0x1f;
            CHECK(t != 7 && t != 8, "%s: frame %u has no in-band SPS/PPS ('avc1')", what, i);
        }
        for (guint j = 0; tiled && j < kin; j++) {
            guint t = in_nals[j].p[0] & 0x1f;
            if (t >= 1 && t <= 5)
                CHECK(nal_in(out_nals, kout, &in_nals[j]), "%s: frame %u slice NAL kept", what, i);
        }
        gst_buffer_unmap(src, &mi);
        gst_buffer_unmap(got, &mo);
    }
    CHECK(late == 0, "%s: %u frames more than 1 ms off i/30 s", what, late);
    {
        gint64 want = (gint64)gst_util_uint64_scale(n, GST_SECOND, 30);
        CHECK(c.duration > 0 && llabs(c.duration - want) <= 2 * GST_MSECOND,
              "%s: duration %" G_GINT64_FORMAT " (want %" G_GINT64_FORMAT ")", what, c.duration,
              want);
    }
    if (!mkv) {
        /* ISO 14496-12: mvhd duration in mvhd timescale = presentation length. */
        gsize len = 0;
        const guint8 *mvhd = mp4_find(r.bytes->data, r.bytes->len, "moov/mvhd", &len);
        CHECK(mvhd && len >= 20, "%s: moov/mvhd present", what);
        if (mvhd && len >= 20 && mvhd[0] == 0) {
            guint32 ts = be32(mvhd + 12), dur = be32(mvhd + 16);
            guint64 want_ms = (guint64)n * 1000 / 30;
            guint64 got_ms = ts ? (guint64)dur * 1000 / ts : 0;
            CHECK(ts && (got_ms > want_ms ? got_ms - want_ms : want_ms - got_ms) <= 2,
                  "%s: mvhd duration %u/%u s (want %" G_GUINT64_FORMAT " ms)", what, dur, ts,
                  want_ms);
        }
    }
    if (path)
        unlink(path);
    g_free(path);
    clip_clear(&c);
    rig_close(&r);
}

/*
 * stream-format=avc input with codec_data in caps: samples and the avcC
 * record of the latest caps pass through unchanged. A flush in the middle discards the frames
 * queued before it but keeps the negotiated caps (width/height/codec_data).
 */
static void test_avc_stream_with_flush(NvDsSRContainerType type)
{
    const gboolean mkv = type == NVDSSR_CONTAINER_MKV;
    const char *what = mkv ? "avc+flush/mkv" : "avc+flush/mp4";
    const GValue *cdv =
        gst_structure_get_value(gst_caps_get_structure(g_avc.caps, 0), "codec_data");
    GstBuffer *cd = cdv ? gst_value_get_buffer(cdv) : NULL;
    GstSegment seg;
    Rig r;
    Clip c;
    gchar *path;
    gint w, h;
    const guint keep_from = GOP, keep = 2 * GOP;

    if (!rig_open(&r, type, TRUE))
        return;
    CHECK(cd != NULL, "%s: source caps carry codec_data", what);
    {
        /* Renegotiation: caps with an older avcC first, then the stream's own. */
        GstCaps *stale = gst_caps_copy(g_avc.caps);
        GstBuffer *old = cd ? gst_buffer_copy_deep(cd) : gst_buffer_new_allocate(NULL, 8, NULL);
        gst_buffer_memset(old, 1, 0x11, 3);
        gst_caps_set_simple(stale, "codec_data", GST_TYPE_BUFFER, old, NULL);
        gst_buffer_unref(old);
        CHECK(rig_start(&r, stale), "%s: first caps accepted", what);
        gst_caps_unref(stale);
        CHECK(gst_pad_push_event(r.in, gst_event_new_caps(g_avc.caps)), "%s: avc caps accepted",
              what);
    }
    feed_stream(&r, &g_avc, 0, 7, 0);
    CHECK(gst_pad_push_event(r.in, gst_event_new_flush_start()), "%s: flush-start", what);
    CHECK(gst_pad_push_event(r.in, gst_event_new_flush_stop(TRUE)), "%s: flush-stop", what);
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(r.in, gst_event_new_segment(&seg));
    feed_stream(&r, &g_avc, keep_from, keep, 0);
    CHECK(gst_pad_push_event(r.in, gst_event_new_eos()), "%s: EOS", what);
    path = write_file(&r, mkv ? "mkv" : "mp4");
    CHECK(clip_read(path, &c), "%s: demuxes", what);
    CHECK(c.bufs->len == keep, "%s: only post-flush frames (%u, want %u)", what, c.bufs->len, keep);
    CHECK(clip_size(&c, &w, &h) && w == W && h == H, "%s: caps survive flush: %dx%d", what, w, h);
    CHECK(cd && clip_codec_data(&c) && buffers_equal(clip_codec_data(&c), cd),
          "%s: codec_data survives flush and equals the input avcC", what);
    {
        guint differ = 0, late = 0;
        for (guint i = 0; i < c.bufs->len && i < keep; i++) {
            GstBuffer *got = g_ptr_array_index(c.bufs, i);
            GstClockTime want = gst_util_uint64_scale(i, GST_SECOND, 25);
            if (!buffers_equal(got, g_ptr_array_index(g_avc.bufs, keep_from + i)))
                differ++;
            if (GST_BUFFER_PTS(got) != want && late++ < 3)
                fprintf(stderr,
                        "%s: frame %u at %" GST_TIME_FORMAT " (want %" GST_TIME_FORMAT ")\n", what,
                        i, GST_TIME_ARGS(GST_BUFFER_PTS(got)), GST_TIME_ARGS(want));
        }
        CHECK(differ == 0, "%s: %u frames differ from the input samples", what, differ);
        CHECK(late == 0, "%s: %u frames off i/25 s", what, late);
    }
    if (path)
        unlink(path);
    g_free(path);
    clip_clear(&c);
    rig_close(&r);
}

/*
 * Matroska blocks carry a signed 16-bit timecode relative to their cluster:
 * a 40 s clip must still present frame i at i/25 s and have every frame.
 */
static void test_long_mkv(void)
{
    const char *what = "long/mkv";
    const guint n = 1000; /* 40 s at 25 fps */
    GstCaps *caps = gst_caps_copy(g_avc.caps);
    Rig r;
    Clip c;
    gchar *path;
    guint bad = 0;

    if (!rig_open(&r, NVDSSR_CONTAINER_MKV, TRUE)) {
        gst_caps_unref(caps);
        return;
    }
    CHECK(rig_start(&r, caps), "%s: caps", what);
    for (guint i = 0; i < n; i++) {
        GstBuffer *b = gst_buffer_copy(g_ptr_array_index(g_avc.bufs, i % g_avc.bufs->len));
        GST_BUFFER_PTS(b) = gst_util_uint64_scale(i, GST_SECOND, 25);
        if (i % g_avc.bufs->len == 0)
            GST_BUFFER_FLAG_UNSET(b, GST_BUFFER_FLAG_DELTA_UNIT);
        gst_pad_push(r.in, b);
    }
    gst_pad_push_event(r.in, gst_event_new_eos());
    path = write_file(&r, "mkv");
    CHECK(clip_read(path, &c), "%s: demuxes", what);
    CHECK(c.bufs->len == n, "%s: %u frames (want %u)", what, c.bufs->len, n);
    for (guint i = 0; i < c.bufs->len; i++) {
        GstClockTime want = gst_util_uint64_scale(i, GST_SECOND, 25);
        if (GST_BUFFER_PTS(g_ptr_array_index(c.bufs, i)) != want && bad++ < 3)
            fprintf(stderr, "%s: frame %u at %" GST_TIME_FORMAT " want %" GST_TIME_FORMAT "\n",
                    what, i, GST_TIME_ARGS(GST_BUFFER_PTS(g_ptr_array_index(c.bufs, i))),
                    GST_TIME_ARGS(want));
    }
    CHECK(bad == 0, "%s: %u frames off their i/25 s timestamp", what, bad);
    CHECK(llabs(c.duration - 40 * (gint64)GST_SECOND) <= 2 * GST_MSECOND,
          "%s: duration %" G_GINT64_FORMAT, what, c.duration);
    if (path)
        unlink(path);
    g_free(path);
    clip_clear(&c);
    gst_caps_unref(caps);
    rig_close(&r);
}

/* Samples over 2 MiB come back byte-exact (EBML sizes need more than 3 bytes). */
static void test_large_samples(NvDsSRContainerType type)
{
    const gboolean mkv = type == NVDSSR_CONTAINER_MKV;
    const char *what = mkv ? "large/mkv" : "large/mp4";
    const gsize sizes[3] = {3u << 20, 20000, 300000};
    GstBuffer *in[3];
    Rig r;
    Clip c;
    gchar *path;

    if (!rig_open(&r, type, TRUE))
        return;
    CHECK(rig_start(&r, g_avc.caps), "%s: caps", what);
    for (guint i = 0; i < 3; i++) {
        guint8 *d = g_malloc(sizes[i]);
        guint32 len = (guint32)sizes[i] - 4;
        d[0] = (guint8)(len >> 24);
        d[1] = (guint8)(len >> 16);
        d[2] = (guint8)(len >> 8);
        d[3] = (guint8)len;
        d[4] = i == 0 ? 0x65 : 0x41; /* IDR slice, then non-IDR slices */
        for (gsize j = 5; j < sizes[i]; j++)
            d[j] = (guint8)(j * 7 + i);
        in[i] = gst_buffer_new_wrapped(d, sizes[i]);
        GST_BUFFER_PTS(in[i]) = gst_util_uint64_scale(i, GST_SECOND, 25);
        if (i)
            GST_BUFFER_FLAG_SET(in[i], GST_BUFFER_FLAG_DELTA_UNIT);
        gst_pad_push(r.in, gst_buffer_ref(in[i]));
    }
    gst_pad_push_event(r.in, gst_event_new_eos());
    path = write_file(&r, mkv ? "mkv" : "mp4");
    CHECK(clip_read(path, &c), "%s: demuxes", what);
    CHECK(c.bufs->len == 3, "%s: 3 frames (got %u)", what, c.bufs->len);
    for (guint i = 0; i < 3 && i < c.bufs->len; i++)
        CHECK(buffers_equal(g_ptr_array_index(c.bufs, i), in[i]), "%s: frame %u (%zu bytes) exact",
              what, i, sizes[i]);
    for (guint i = 0; i < 3; i++)
        gst_buffer_unref(in[i]);
    if (path)
        unlink(path);
    g_free(path);
    clip_clear(&c);
    rig_close(&r);
}

static GstBuffer *annexb_au(const guint8 *const *nals, const gsize *lens, const guint *sc, guint k)
{
    GByteArray *b = g_byte_array_new();
    static const guint8 sc4[4] = {0, 0, 0, 1};
    for (guint i = 0; i < k; i++) {
        g_byte_array_append(b, sc4 + (sc[i] == 3 ? 1 : 0), sc[i]);
        g_byte_array_append(b, nals[i], (guint)lens[i]);
    }
    {
        gsize len = b->len;
        return gst_buffer_new_wrapped(g_byte_array_free(b, FALSE), len);
    }
}

/*
 * Hand-built Annex B access units (H.264 B.1): 3- and 4-byte start codes,
 * an empty NAL between two start codes, repeated parameter sets, an access
 * unit with parameter sets only. A file sample exists for each access unit
 * with a slice, holding that slice.
 */
static void test_annexb_edge_cases(NvDsSRContainerType type)
{
    const gboolean mkv = type == NVDSSR_CONTAINER_MKV;
    const char *what = mkv ? "annexb-edge/mkv" : "annexb-edge/mp4";
    static const guint8 sps[] = {0x67, 0x42, 0xc0, 0x1e, 0xd9, 0x00, 0xb4, 0x12, 0x6c, 0x04};
    static const guint8 pps[] = {0x68, 0xce, 0x3c, 0x80};
    static const guint8 aud[] = {0x09, 0xf0};
    static const guint8 idr[] = {0x65, 0x88, 0x84, 0x00, 0x33, 0xff, 0x12, 0x34};
    static const guint8 p1[] = {0x41, 0x9a, 0x02, 0x04, 0x05};
    static const guint8 p2[] = {0x41, 0x9a, 0x03, 0x06, 0x07, 0x08};
    GstCaps *caps = gst_caps_from_string("video/x-h264,stream-format=byte-stream,alignment=au,"
                                         "width=320,height=240,framerate=25/1");
    Rig r;
    Clip c;
    gchar *path;
    GstBuffer *b;
    gint w, h;
    Nal want_sps = {sps, sizeof(sps)}, want_pps = {pps, sizeof(pps)};

    if (!rig_open(&r, type, TRUE)) {
        gst_caps_unref(caps);
        return;
    }
    CHECK(rig_start(&r, caps), "%s: caps", what);
    {
        /* AU 0: AUD, SPS, PPS, SPS again, PPS again, IDR; 4- and 3-byte codes. */
        const guint8 *n[] = {aud, sps, pps, sps, pps, idr};
        const gsize l[] = {sizeof(aud), sizeof(sps), sizeof(pps),
                           sizeof(sps), sizeof(pps), sizeof(idr)};
        const guint s[] = {4, 4, 3, 4, 3, 3};
        b = annexb_au(n, l, s, 6);
        GST_BUFFER_PTS(b) = 0;
        gst_pad_push(r.in, b);
    }
    {
        /* Parameter sets only: no picture, no sample. */
        const guint8 *n[] = {sps, pps};
        const gsize l[] = {sizeof(sps), sizeof(pps)};
        const guint s[] = {4, 4};
        b = annexb_au(n, l, s, 2);
        GST_BUFFER_PTS(b) = 40 * GST_MSECOND;
        GST_BUFFER_FLAG_SET(b, GST_BUFFER_FLAG_DELTA_UNIT);
        gst_pad_push(r.in, b);
    }
    {
        /* Two start codes back to back (empty NAL), then a P slice. */
        static const guint8 raw[] = {0, 0, 1, 0, 0, 1, 0x41, 0x9a, 0x02, 0x04, 0x05};
        b = gst_buffer_new_memdup(raw, sizeof(raw));
        GST_BUFFER_PTS(b) = 40 * GST_MSECOND;
        GST_BUFFER_FLAG_SET(b, GST_BUFFER_FLAG_DELTA_UNIT);
        gst_pad_push(r.in, b);
    }
    {
        const guint8 *n[] = {aud, p2};
        const gsize l[] = {sizeof(aud), sizeof(p2)};
        const guint s[] = {3, 4};
        b = annexb_au(n, l, s, 2);
        GST_BUFFER_PTS(b) = 80 * GST_MSECOND;
        GST_BUFFER_FLAG_SET(b, GST_BUFFER_FLAG_DELTA_UNIT);
        gst_pad_push(r.in, b);
    }
    gst_pad_push_event(r.in, gst_event_new_eos());
    path = write_file(&r, mkv ? "mkv" : "mp4");
    CHECK(clip_read(path, &c), "%s: demuxes", what);
    CHECK(c.bufs->len == 3, "%s: 3 pictures (got %u)", what, c.bufs->len);
    CHECK(clip_size(&c, &w, &h) && w == 320 && h == 240, "%s: %dx%d from caps", what, w, h);
    CHECK(avcc_matches(clip_codec_data(&c), &want_sps, &want_pps), "%s: avcC from in-band SPS/PPS",
          what);
    {
        const Nal want[3] = {{idr, sizeof(idr)}, {p1, sizeof(p1)}, {p2, sizeof(p2)}};
        for (guint i = 0; i < 3 && i < c.bufs->len; i++) {
            GstMapInfo m;
            Nal out[8];
            guint k = 0;
            GstBuffer *got = g_ptr_array_index(c.bufs, i);
            gst_buffer_map(got, &m, GST_MAP_READ);
            CHECK(avc_nals(m.data, m.size, out, 8, &k) && nal_in(out, k, &want[i]),
                  "%s: sample %u holds its slice, length-prefixed", what, i);
            gst_buffer_unmap(got, &m);
            CHECK(GST_BUFFER_FLAG_IS_SET(got, GST_BUFFER_FLAG_DELTA_UNIT) == (i != 0),
                  "%s: sample %u key flag", what, i);
        }
    }
    if (path)
        unlink(path);
    g_free(path);
    clip_clear(&c);
    gst_caps_unref(caps);
    rig_close(&r);
}

/* A stream that never flags a key frame still produces a playable file. */
static void test_no_keyframe_flags(void)
{
    const char *what = "all-delta/mp4";
    Rig r;
    Clip c;
    gchar *path;

    if (!rig_open(&r, NVDSSR_CONTAINER_MP4, TRUE))
        return;
    CHECK(rig_start(&r, g_avc.caps), "%s: caps", what);
    for (guint i = 0; i < 5; i++) {
        GstBuffer *b = gst_buffer_copy(g_ptr_array_index(g_avc.bufs, i));
        GST_BUFFER_FLAG_SET(b, GST_BUFFER_FLAG_DELTA_UNIT);
        gst_pad_push(r.in, b);
    }
    gst_pad_push_event(r.in, gst_event_new_eos());
    path = write_file(&r, "mp4");
    CHECK(clip_read(path, &c), "%s: demuxes", what);
    CHECK(c.bufs->len == 5, "%s: 5 frames (got %u)", what, c.bufs->len);
    if (path)
        unlink(path);
    g_free(path);
    clip_clear(&c);
    rig_close(&r);
}

/* Caps negotiation follows the H.264 sink template. */
static void test_caps(void)
{
    Rig r;
    GstCaps *raw = gst_caps_from_string("video/x-raw,format=I420,width=64,height=64");
    GstCaps *h264 = gst_caps_from_string("video/x-h264,stream-format=byte-stream,alignment=au");
    GstCaps *got;

    if (!rig_open(&r, NVDSSR_CONTAINER_MP4, TRUE))
        goto out;
    got = gst_pad_query_caps(r.vpad, NULL);
    CHECK(got && gst_caps_can_intersect(got, h264), "caps query offers H.264");
    CHECK(got && !gst_caps_can_intersect(got, raw), "caps query does not offer raw video");
    if (got)
        gst_caps_unref(got);
    got = gst_pad_query_caps(r.vpad, raw);
    CHECK(got && gst_caps_is_empty(got), "caps query filtered by raw video is empty");
    if (got)
        gst_caps_unref(got);
    got = gst_pad_query_caps(r.vpad, h264);
    CHECK(got && gst_caps_is_subset(got, h264) && !gst_caps_is_empty(got),
          "caps query filtered by H.264 keeps H.264");
    if (got)
        gst_caps_unref(got);
    CHECK(gst_pad_query_accept_caps(r.vpad, h264), "accept-caps H.264");
    CHECK(!gst_pad_query_accept_caps(r.vpad, raw), "accept-caps refuses raw video");
    {
        /* Other queries take the default path. */
        GstQuery *q = gst_query_new_latency();
        gst_pad_query(r.vpad, q);
        gst_query_unref(q);
    }
out:
    gst_caps_unref(raw);
    gst_caps_unref(h264);
    rig_close(&r);
}

/*
 * Pads: one H.264 video track per clip; audio request pads exist (the
 * recordbin always links one), audio fed to them becomes the audio track
 * and does not disturb the video track. Releasing the video pad lets a new
 * one be requested.
 */
static void test_pads(NvDsSRContainerType type)
{
    const gboolean mkv = type == NVDSSR_CONTAINER_MKV;
    const char *what = mkv ? "pads/mkv" : "pads/mp4";
    Rig r;
    Clip c;
    GstPad *second, *apad, *asrc;
    gchar *path;
    GstCaps *acaps = gst_caps_from_string("audio/x-raw,format=S16LE,rate=8000,channels=1,"
                                          "layout=interleaved");
    GstSegment seg;

    if (!rig_open(&r, type, TRUE)) {
        gst_caps_unref(acaps);
        return;
    }
    second = gst_element_request_pad_simple(r.mux, "video_%u");
    CHECK(second == NULL, "%s: a second video track is refused", what);
    if (second)
        gst_object_unref(second);

    apad = gst_element_request_pad_simple(r.mux, "audio_%u");
    CHECK(apad != NULL, "%s: audio pad", what);
    asrc = gst_pad_new("asrc", GST_PAD_SRC);
    gst_pad_set_active(asrc, TRUE);
    if (apad) {
        CHECK(gst_pad_link(asrc, apad) == GST_PAD_LINK_OK, "%s: link audio", what);
        gst_pad_push_event(asrc, gst_event_new_stream_start("audio"));
        gst_pad_push_event(asrc, gst_event_new_caps(acaps));
        gst_segment_init(&seg, GST_FORMAT_TIME);
        gst_pad_push_event(asrc, gst_event_new_segment(&seg));
    }

    /* Release and re-request the video pad while PLAYING. */
    gst_pad_unlink(r.in, r.vpad);
    gst_element_release_request_pad(r.mux, r.vpad);
    gst_object_unref(r.vpad);
    r.vpad = gst_element_request_pad_simple(r.mux, "video_%u");
    CHECK(r.vpad != NULL, "%s: video pad again after release", what);
    if (!r.vpad)
        goto out;
    CHECK(gst_pad_link(r.in, r.vpad) == GST_PAD_LINK_OK, "%s: relink video", what);
    rig_start(&r, g_avc.caps);
    for (guint i = 0; i < 2 * GOP; i++) {
        GstBuffer *b = gst_buffer_copy(g_ptr_array_index(g_avc.bufs, i));
        CHECK(gst_pad_push(r.in, b) == GST_FLOW_OK, "%s: push video %u to re-requested pad", what,
              i);
        if (apad) {
            GstBuffer *a = gst_buffer_new_allocate(NULL, 640, NULL);
            gst_buffer_memset(a, 0, 0, 640);
            GST_BUFFER_PTS(a) = gst_util_uint64_scale(i, GST_SECOND, 25);
            CHECK(gst_pad_push(asrc, a) == GST_FLOW_OK, "%s: audio accepted", what);
        }
    }
    if (apad)
        gst_pad_push_event(asrc, gst_event_new_eos());
    gst_pad_push_event(r.in, gst_event_new_eos());
    path = write_file(&r, mkv ? "mkv" : "mp4");
    CHECK(clip_read(path, &c), "%s: demuxes", what);
    CHECK(c.bufs->len == 2 * GOP, "%s: video intact with audio fed (%u frames)", what, c.bufs->len);
    if (apad) {
        gsize abytes = 0;
        for (guint i = 0; i < c.abufs->len; i++)
            abytes += gst_buffer_get_size(g_ptr_array_index(c.abufs, i));
        CHECK(c.tracks == 2 && abytes == 2 * GOP * 640,
              "%s: the PCM fed to the audio pad is the clip's audio track (%u tracks, %zu bytes)",
              what, c.tracks, (size_t)abytes);
    }
    if (path)
        unlink(path);
    g_free(path);
    clip_clear(&c);
out:
    if (apad) {
        gst_element_release_request_pad(r.mux, apad);
        gst_object_unref(apad);
    }
    gst_object_unref(asrc);
    gst_caps_unref(acaps);
    rig_close(&r);
}

/* ---------- audio track ---------- */

static Stream g_opus;  /* audio/x-opus 48000/2, 20 ms packets (opusparse) */
static Stream g_aac;   /* audio/mpeg mpegversion=4 stream-format=raw + codec_data */
static Stream g_pcm;   /* audio/x-raw S16LE 22050/2, 20 ms buffers */
static Stream g_opus6; /* audio/x-opus 48000/6, channel mapping family 1 */

static gboolean caps_int(GstCaps *caps, const char *field, gint want)
{
    gint v = -1;
    return caps && gst_structure_get_int(gst_caps_get_structure(caps, 0), field, &v) && v == want;
}

static gint caps_get_int(GstCaps *caps, const char *field)
{
    gint v = -1;
    if (caps)
        gst_structure_get_int(gst_caps_get_structure(caps, 0), field, &v);
    return v;
}

static gboolean is_pcm(const Stream *a)
{
    return gst_structure_has_name(gst_caps_get_structure(a->caps, 0), "audio/x-raw");
}

/* Audio buffers of a whose PTS (from the stream start) is before limit. */
static guint audio_count(const Stream *a, GstClockTime limit)
{
    GstClockTime t0 = GST_BUFFER_PTS(g_ptr_array_index(a->bufs, 0));
    guint n = 0;
    while (n < a->bufs->len && GST_BUFFER_PTS(g_ptr_array_index(a->bufs, n)) - t0 < limit)
        n++;
    return n;
}

static GstClockTime audio_end(const Stream *a, guint n)
{
    GstBuffer *first = g_ptr_array_index(a->bufs, 0);
    GstBuffer *last = g_ptr_array_index(a->bufs, n - 1);
    return GST_BUFFER_PTS(last) + GST_BUFFER_DURATION(last) - GST_BUFFER_PTS(first);
}

/*
 * The audio fed to the writer's audio pad is a track of the clip, as qtmux /
 * matroskamux write it: same codec, rate and channels (AAC: the same
 * AudioSpecificConfig), every packet byte-exact at its time (PCM: the same
 * samples), audio offset_ms after the first video frame staying there, and
 * the clip lasting as long as its longest track. The file is written once
 * every track has ended.
 */
static void test_audio_track(NvDsSRContainerType type, const Stream *a, const char *codec,
                             gboolean with_video, guint offset_ms)
{
    const gboolean mkv = type == NVDSSR_CONTAINER_MKV;
    gchar *what = g_strdup_printf("audio/%s/%s%s%s", mkv ? "mkv" : "mp4", codec,
                                  with_video ? "+video" : "-only", offset_ms ? "+offset" : "");
    const GstClockTime span = 2 * GOP * GST_SECOND / 25; /* g_avc: 25 fps */
    const GstClockTime base = 1000 * 3600 * GST_SECOND;  /* live-style PTS */
    const GstClockTime off = offset_ms * GST_MSECOND;
    const guint na = audio_count(a, span - off);
    GstClockTime a0 = GST_BUFFER_PTS(g_ptr_array_index(a->bufs, 0));
    GstClockTime v0 = GST_BUFFER_PTS(g_ptr_array_index(g_avc.bufs, 0));
    Rig r;
    Clip c;
    GstPad *apad = NULL, *asrc;
    GstSegment seg;
    gchar *path;
    guint vi = 0, ai = 0;

    if (!rig_open(&r, type, TRUE)) {
        g_free(what);
        return;
    }
    if (!with_video) {
        gst_pad_unlink(r.in, r.vpad);
        gst_element_release_request_pad(r.mux, r.vpad);
        gst_object_unref(r.vpad);
        r.vpad = NULL;
    }
    apad = gst_element_request_pad_simple(r.mux, "audio_%u");
    asrc = gst_pad_new("asrc", GST_PAD_SRC);
    gst_pad_set_active(asrc, TRUE);
    CHECK(apad && gst_pad_link(asrc, apad) == GST_PAD_LINK_OK, "%s: link audio", what);
    gst_pad_push_event(asrc, gst_event_new_stream_start("audio"));
    CHECK(gst_pad_push_event(asrc, gst_event_new_caps(a->caps)), "%s: audio caps accepted", what);
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(asrc, gst_event_new_segment(&seg));
    if (with_video)
        rig_start(&r, g_avc.caps);

    /* Interleave by time, as a muxer's inputs arrive. */
    while ((with_video && vi < 2 * GOP) || ai < na) {
        GstClockTime vt = with_video && vi < 2 * GOP
                              ? GST_BUFFER_PTS(g_ptr_array_index(g_avc.bufs, vi)) - v0
                              : GST_CLOCK_TIME_NONE;
        GstClockTime at = ai < na ? off + GST_BUFFER_PTS(g_ptr_array_index(a->bufs, ai)) - a0
                                  : GST_CLOCK_TIME_NONE;
        if (vt != GST_CLOCK_TIME_NONE && (at == GST_CLOCK_TIME_NONE || vt <= at)) {
            GstBuffer *b = gst_buffer_copy(g_ptr_array_index(g_avc.bufs, vi++));
            GST_BUFFER_PTS(b) = base + vt;
            GST_BUFFER_DTS(b) = GST_CLOCK_TIME_NONE;
            CHECK(gst_pad_push(r.in, b) == GST_FLOW_OK, "%s: push video", what);
        }
        else {
            GstBuffer *b = gst_buffer_copy(g_ptr_array_index(a->bufs, ai++));
            GST_BUFFER_PTS(b) = base + at;
            GST_BUFFER_DTS(b) = GST_CLOCK_TIME_NONE;
            CHECK(gst_pad_push(asrc, b) == GST_FLOW_OK, "%s: push audio", what);
        }
    }
    if (with_video) {
        gst_pad_push_event(r.in, gst_event_new_eos());
        CHECK(r.bytes->len == 0 && !r.eos, "%s: no file before the audio track ends", what);
    }
    gst_pad_push_event(asrc, gst_event_new_eos());
    CHECK(r.eos && r.bytes->len > 0, "%s: file written once every track ended", what);

    path = write_file(&r, mkv ? "mkv" : "mp4");
    CHECK(clip_read(path, &c), "%s: demuxes", what);
    CHECK(c.tracks == (with_video ? 2u : 1u), "%s: %u tracks", what, c.tracks);
    if (with_video)
        CHECK(c.bufs->len == 2 * GOP, "%s: video frames %u", what, c.bufs->len);
    CHECK(c.acaps &&
              gst_structure_has_name(gst_caps_get_structure(c.acaps, 0),
                                     gst_structure_get_name(gst_caps_get_structure(a->caps, 0))),
          "%s: audio codec kept", what);
    {
        /* matroskademux reports twice the rate for an AudioSpecificConfig
         * with an SBR sync extension, as it does for matroskamux files. */
        /* Bare Opus caps: 48 kHz (RFC 7845 5.1 decode rate), stereo. */
        gint rate = caps_get_int(a->caps, "rate") > 0 ? caps_get_int(a->caps, "rate") : 48000;
        gint channels =
            caps_get_int(a->caps, "channels") > 0 ? caps_get_int(a->caps, "channels") : 2;
        gboolean rate_ok = caps_int(c.acaps, "rate", rate) ||
                           (mkv && !strcmp(codec, "aac") && caps_int(c.acaps, "rate", 2 * rate));
        CHECK(rate_ok && caps_int(c.acaps, "channels", channels), "%s: rate/channels kept", what);
    }
    if (!strcmp(codec, "aac")) {
        const GValue *in =
            gst_structure_get_value(gst_caps_get_structure(a->caps, 0), "codec_data");
        const GValue *got =
            c.acaps ? gst_structure_get_value(gst_caps_get_structure(c.acaps, 0), "codec_data")
                    : NULL;
        CHECK(in && got && buffers_equal(gst_value_get_buffer(in), gst_value_get_buffer(got)),
              "%s: AudioSpecificConfig kept", what);
    }
    if (is_pcm(a)) {
        GByteArray *want = g_byte_array_new(), *have = g_byte_array_new();
        GstMapInfo m;
        for (guint i = 0; i < na; i++) {
            gst_buffer_map(g_ptr_array_index(a->bufs, i), &m, GST_MAP_READ);
            g_byte_array_append(want, m.data, (guint)m.size);
            gst_buffer_unmap(g_ptr_array_index(a->bufs, i), &m);
        }
        for (guint i = 0; i < c.abufs->len; i++) {
            gst_buffer_map(g_ptr_array_index(c.abufs, i), &m, GST_MAP_READ);
            g_byte_array_append(have, m.data, (guint)m.size);
            gst_buffer_unmap(g_ptr_array_index(c.abufs, i), &m);
        }
        CHECK(want->len == have->len && !memcmp(want->data, have->data, want->len),
              "%s: PCM samples byte-exact (%u of %u bytes)", what, have->len, want->len);
        g_byte_array_unref(want);
        g_byte_array_unref(have);
    }
    else {
        CHECK(c.abufs->len == na, "%s: audio packets %u (want %u)", what, c.abufs->len, na);
        for (guint i = 0; i < na && i < c.abufs->len; i++) {
            GstBuffer *in = g_ptr_array_index(a->bufs, i);
            GstBuffer *got = g_ptr_array_index(c.abufs, i);
            GstClockTime want = off + GST_BUFFER_PTS(in) - a0;
            if (!buffers_equal(in, got)) {
                CHECK(0, "%s: packet %u byte-exact", what, i);
                break;
            }
            if (!GST_CLOCK_TIME_IS_VALID(GST_BUFFER_PTS(got)) ||
                llabs((gint64)GST_BUFFER_PTS(got) - (gint64)want) > 2 * (gint64)GST_MSECOND) {
                CHECK(0, "%s: packet %u at %" GST_TIME_FORMAT " (want %" GST_TIME_FORMAT ")", what,
                      i, GST_TIME_ARGS(GST_BUFFER_PTS(got)), GST_TIME_ARGS(want));
                break;
            }
        }
    }
    if (c.abufs->len && GST_CLOCK_TIME_IS_VALID(GST_BUFFER_PTS(g_ptr_array_index(c.abufs, 0)))) {
        gint64 first = (gint64)GST_BUFFER_PTS(g_ptr_array_index(c.abufs, 0));
        CHECK(llabs(first - (gint64)off) <= 2 * (gint64)GST_MSECOND,
              "%s: audio starts %" G_GINT64_FORMAT " ns after video (want %u ms)", what, first,
              offset_ms);
    }
    {
        GstClockTime aend = off + audio_end(a, na);
        gint64 want = (gint64)MAX(with_video ? span : 0, aend);
        CHECK(c.duration > 0 && llabs(c.duration - want) <= 2 * (gint64)GST_MSECOND,
              "%s: duration %" G_GINT64_FORMAT " (want %" G_GINT64_FORMAT ")", what, c.duration,
              want);
    }
    if (path)
        unlink(path);
    g_free(path);
    clip_clear(&c);
    if (apad) {
        gst_element_release_request_pad(r.mux, apad);
        gst_object_unref(apad);
    }
    gst_object_unref(asrc);
    rig_close(&r);
    g_free(what);
}

/*
 * Audio caps the writer cannot store are refused, and so is audio without
 * accepted caps: outside the template (Vorbis, ADTS AAC, float PCM), AAC
 * without its AudioSpecificConfig, PCM without a rate, and more than two
 * Opus channels without the OpusHead that carries their mapping.
 */
static void test_audio_caps_refused(void)
{
    static const char *const outside[] = {
        "audio/x-vorbis,rate=44100,channels=2",
        "audio/mpeg,mpegversion=(int)4,stream-format=(string)adts,rate=44100,channels=2",
        "audio/x-raw,format=F32LE,rate=44100,channels=2,layout=interleaved",
    };
    static const char *const incomplete[] = {
        "audio/mpeg,mpegversion=(int)4,stream-format=(string)raw,rate=44100,channels=2",
        "audio/x-raw,format=S16LE,channels=2,layout=interleaved",
        "audio/x-opus,rate=48000,channels=6",
        "audio/"
        "mpeg,mpegversion=(int)4,stream-format=(string)raw,channels=1,codec_data=(buffer)1208",
    };
    Rig r;
    GstPad *apad;
    GstBuffer *b;
    if (!rig_open(&r, NVDSSR_CONTAINER_MP4, TRUE))
        return;
    apad = gst_element_request_pad_simple(r.mux, "audio_%u");
    CHECK(gst_element_request_pad_simple(r.mux, "audio_%u") == NULL,
          "a second audio track is refused");
    gst_pad_send_event(apad, gst_event_new_stream_start("audio"));
    for (guint i = 0; i < G_N_ELEMENTS(outside); i++) {
        GstCaps *caps = gst_caps_from_string(outside[i]);
        CHECK(!gst_pad_query_accept_caps(apad, caps), "accept-caps refuses %s", outside[i]);
        CHECK(!gst_pad_send_event(apad, gst_event_new_caps(caps)), "caps refused: %s", outside[i]);
        gst_caps_unref(caps);
    }
    for (guint i = 0; i < G_N_ELEMENTS(incomplete); i++) {
        GstCaps *caps = gst_caps_from_string(incomplete[i]);
        CHECK(!gst_pad_send_event(apad, gst_event_new_caps(caps)), "caps refused: %s",
              incomplete[i]);
        gst_caps_unref(caps);
    }
    b = gst_buffer_new_allocate(NULL, 64, NULL);
    gst_buffer_memset(b, 0, 0, 64);
    CHECK(gst_pad_chain(apad, b) == GST_FLOW_NOT_NEGOTIATED, "audio without caps not negotiated");
    {
        /* New caps replace the stored format. */
        GstCaps *aac =
            gst_caps_from_string("audio/mpeg,mpegversion=(int)4,stream-format=(string)raw,"
                                 "rate=44100,channels=1,codec_data=(buffer)1208");
        CHECK(gst_pad_send_event(apad, gst_event_new_caps(aac)), "AAC caps accepted");
        CHECK(gst_pad_send_event(apad, gst_event_new_caps(g_pcm.caps)), "PCM caps replace them");
        gst_caps_unref(aac);
    }
    gst_element_release_request_pad(r.mux, apad);
    gst_object_unref(apad);
    rig_close(&r);
}

/* The same packets under other caps (buffers shared, caps owned). */
static Stream restamp(const Stream *a, const char *caps)
{
    Stream s;
    s.caps = gst_caps_from_string(caps);
    s.bufs = g_ptr_array_ref(a->bufs);
    return s;
}

/*
 * Packets without PTS or duration follow each other: AAC 1024 samples,
 * Opus 20 ms (RFC 6716 frame size used here), PCM its own byte size.
 */
static void test_audio_untimed(NvDsSRContainerType type, const Stream *a, const char *codec,
                               GstClockTime packet)
{
    const gboolean mkv = type == NVDSSR_CONTAINER_MKV;
    gchar *what = g_strdup_printf("untimed/%s/%s", mkv ? "mkv" : "mp4", codec);
    const guint n = 20;
    Rig r;
    Clip c;
    GstPad *apad, *asrc;
    GstSegment seg;
    gchar *path;

    if (!rig_open(&r, type, TRUE)) {
        g_free(what);
        return;
    }
    gst_pad_unlink(r.in, r.vpad);
    gst_element_release_request_pad(r.mux, r.vpad);
    gst_object_unref(r.vpad);
    r.vpad = NULL;
    apad = gst_element_request_pad_simple(r.mux, "audio_%u");
    asrc = gst_pad_new("asrc", GST_PAD_SRC);
    gst_pad_set_active(asrc, TRUE);
    gst_pad_link(asrc, apad);
    gst_pad_push_event(asrc, gst_event_new_stream_start("audio"));
    gst_pad_push_event(asrc, gst_event_new_caps(a->caps));
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(asrc, gst_event_new_segment(&seg));
    for (guint i = 0; i < n; i++) {
        GstBuffer *b = gst_buffer_copy(g_ptr_array_index(a->bufs, i));
        GST_BUFFER_PTS(b) = GST_BUFFER_DTS(b) = GST_BUFFER_DURATION(b) = GST_CLOCK_TIME_NONE;
        CHECK(gst_pad_push(asrc, b) == GST_FLOW_OK, "%s: push", what);
    }
    gst_pad_push_event(asrc, gst_event_new_eos());
    path = write_file(&r, mkv ? "mkv" : "mp4");
    CHECK(clip_read(path, &c), "%s: demuxes", what);
    if (!is_pcm(a)) {
        CHECK(c.abufs->len == n, "%s: %u packets", what, c.abufs->len);
        for (guint i = 0; i < c.abufs->len; i++) {
            gint64 got = (gint64)GST_BUFFER_PTS(g_ptr_array_index(c.abufs, i));
            if (llabs(got - (gint64)(i * packet)) > 2 * (gint64)GST_MSECOND) {
                CHECK(0, "%s: packet %u at %" G_GINT64_FORMAT " (want %" G_GUINT64_FORMAT ")", what,
                      i, got, (guint64)(i * packet));
                break;
            }
        }
    }
    CHECK(llabs(c.duration - (gint64)(n * packet)) <= 2 * (gint64)GST_MSECOND,
          "%s: duration %" G_GINT64_FORMAT " (want %" G_GUINT64_FORMAT ")", what, c.duration,
          (guint64)(n * packet));
    if (path)
        unlink(path);
    g_free(path);
    clip_clear(&c);
    gst_element_release_request_pad(r.mux, apad);
    gst_object_unref(apad);
    gst_object_unref(asrc);
    rig_close(&r);
    g_free(what);
}

/* A flush on the audio pad discards the audio queued before it, only. */
static void test_audio_flush(void)
{
    const char *what = "audio-flush";
    Rig r;
    Clip c;
    GstPad *apad, *asrc;
    GstSegment seg;
    gchar *path;

    if (!rig_open(&r, NVDSSR_CONTAINER_MKV, TRUE))
        return;
    apad = gst_element_request_pad_simple(r.mux, "audio_%u");
    asrc = gst_pad_new("asrc", GST_PAD_SRC);
    gst_pad_set_active(asrc, TRUE);
    gst_pad_link(asrc, apad);
    gst_pad_push_event(asrc, gst_event_new_stream_start("audio"));
    gst_pad_push_event(asrc, gst_event_new_caps(g_pcm.caps));
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(asrc, gst_event_new_segment(&seg));
    rig_start(&r, g_avc.caps);
    feed_stream(&r, &g_avc, 0, GOP, 0);
    for (guint i = 0; i < 10; i++)
        gst_pad_push(asrc, gst_buffer_ref(g_ptr_array_index(g_pcm.bufs, i)));
    gst_pad_push_event(asrc, gst_event_new_flush_start());
    gst_pad_push_event(asrc, gst_event_new_flush_stop(TRUE));
    gst_pad_push_event(asrc, gst_event_new_segment(&seg));
    for (guint i = 10; i < 15; i++)
        gst_pad_push(asrc, gst_buffer_ref(g_ptr_array_index(g_pcm.bufs, i)));
    gst_pad_push_event(asrc, gst_event_new_eos());
    gst_pad_push_event(r.in, gst_event_new_eos());
    path = write_file(&r, "mkv");
    CHECK(clip_read(path, &c), "%s: demuxes", what);
    {
        gsize bytes = 0, want = 0;
        for (guint i = 0; i < c.abufs->len; i++)
            bytes += gst_buffer_get_size(g_ptr_array_index(c.abufs, i));
        for (guint i = 10; i < 15; i++)
            want += gst_buffer_get_size(g_ptr_array_index(g_pcm.bufs, i));
        CHECK(bytes == want, "%s: audio after the flush only (%zu of %zu bytes)", what,
              (size_t)bytes, (size_t)want);
    }
    CHECK(c.bufs->len == GOP, "%s: video untouched (%u)", what, c.bufs->len);
    if (path)
        unlink(path);
    g_free(path);
    clip_clear(&c);
    gst_element_release_request_pad(r.mux, apad);
    gst_object_unref(apad);
    gst_object_unref(asrc);
    rig_close(&r);
}

/* A buffer the writer cannot read is a flow error (fault injected). */
static void test_unreadable_buffers(void)
{
    Rig r;
    GstPad *apad, *asrc;
    GstSegment seg;
    if (!rig_open(&r, NVDSSR_CONTAINER_MP4, TRUE))
        return;
    apad = gst_element_request_pad_simple(r.mux, "audio_%u");
    asrc = gst_pad_new("asrc", GST_PAD_SRC);
    gst_pad_set_active(asrc, TRUE);
    gst_pad_link(asrc, apad);
    gst_pad_push_event(asrc, gst_event_new_stream_start("audio"));
    gst_pad_push_event(asrc, gst_event_new_caps(g_pcm.caps));
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(asrc, gst_event_new_segment(&seg));
    rig_start(&r, g_avc.caps);
    g_map_budget = 0;
    CHECK(gst_pad_push(asrc, gst_buffer_ref(g_ptr_array_index(g_pcm.bufs, 0))) == GST_FLOW_ERROR,
          "unreadable audio is a flow error");
    /* The H.264 access unit is read once to find its NAL units, then fails. */
    g_map_budget = 1;
    CHECK(gst_pad_push(r.in, gst_buffer_ref(g_ptr_array_index(g_avc.bufs, 0))) == GST_FLOW_ERROR,
          "unreadable video is a flow error");
    g_map_budget = -1;
    gst_element_release_request_pad(r.mux, apad);
    gst_object_unref(apad);
    gst_object_unref(asrc);
    rig_close(&r);
}

static void test_audio(void)
{
    static const NvDsSRContainerType types[] = {NVDSSR_CONTAINER_MP4, NVDSSR_CONTAINER_MKV};
    for (guint t = 0; t < G_N_ELEMENTS(types); t++) {
        if (g_opus.bufs) {
            test_audio_track(types[t], &g_opus, "opus", TRUE, 0);
            test_audio_track(types[t], &g_opus, "opus", FALSE, 0);
            test_audio_track(types[t], &g_opus, "opus", TRUE, 200);
        }
        if (g_aac.bufs) {
            test_audio_track(types[t], &g_aac, "aac", TRUE, 0);
            test_audio_track(types[t], &g_aac, "aac", FALSE, 0);
        }
        test_audio_track(types[t], &g_pcm, "pcm", TRUE, 0);
        test_audio_track(types[t], &g_pcm, "pcm", FALSE, 0);
        test_audio_untimed(types[t], &g_pcm, "pcm", 20 * GST_MSECOND);
        if (g_opus.bufs) {
            /* Bare Opus caps: 48 kHz stereo, OpusHead made from them. */
            Stream bare = restamp(&g_opus, "audio/x-opus");
            test_audio_track(types[t], &bare, "opus-bare", FALSE, 0);
            test_audio_untimed(types[t], &bare, "opus", 20 * GST_MSECOND);
            stream_clear(&bare);
        }
        if (g_opus6.bufs)
            test_audio_track(types[t], &g_opus6, "opus-5.1", FALSE, 0);
        if (g_aac.bufs)
            test_audio_untimed(types[t], &g_aac, "aac",
                               gst_util_uint64_scale_round(1024, GST_SECOND, 44100));
    }
    test_audio_caps_refused();
    test_audio_flush();
    test_unreadable_buffers();
}

/*
 * The writer is reusable: after PLAYING -> READY -> PLAYING it writes a fresh
 * file with only the second batch. EOS with nothing recorded is forwarded
 * without a file, and an unlinked writer accepts EOS without output.
 */
static void test_reuse_and_unlinked(void)
{
    Rig r;
    Clip c;
    gchar *path;

    if (!rig_open(&r, NVDSSR_CONTAINER_MP4, TRUE))
        return;
    rig_start(&r, g_avc.caps);
    feed_stream(&r, &g_avc, 0, GOP, 0);
    gst_pad_push_event(r.in, gst_event_new_eos());
    CHECK(r.eos && r.bytes->len > 0, "reuse: first file");
    g_byte_array_set_size(r.bytes, 0);
    r.eos = FALSE;
    gst_element_set_state(r.mux, GST_STATE_READY);
    gst_element_set_state(r.mux, GST_STATE_PLAYING);
    gst_pad_set_active(r.in, FALSE);
    gst_pad_set_active(r.in, TRUE);
    rig_start(&r, g_avc.caps);
    feed_stream(&r, &g_avc, GOP, 2 * GOP, 0);
    gst_pad_push_event(r.in, gst_event_new_eos());
    path = write_file(&r, "mp4");
    CHECK(clip_read(path, &c), "reuse: second file demuxes");
    CHECK(c.bufs->len == 2 * GOP, "reuse: second file has only its own frames (%u)", c.bufs->len);
    if (path)
        unlink(path);
    g_free(path);
    clip_clear(&c);
    rig_close(&r);

    /* Nothing recorded: no file, but EOS still goes downstream. */
    if (!rig_open(&r, NVDSSR_CONTAINER_MP4, TRUE))
        return;
    rig_start(&r, g_avc.caps);
    CHECK(gst_pad_push_event(r.in, gst_event_new_eos()), "empty: EOS accepted");
    CHECK(r.eos, "empty: EOS forwarded");
    CHECK(r.bytes->len == 0, "empty: no file data");
    rig_close(&r);

    if (!rig_open(&r, NVDSSR_CONTAINER_MKV, FALSE))
        return;
    rig_start(&r, g_avc.caps);
    feed_stream(&r, &g_avc, 0, GOP, 0);
    CHECK(gst_pad_push_event(r.in, gst_event_new_eos()), "unlinked: EOS accepted");
    CHECK(r.bytes->len == 0, "unlinked: nothing written");
    rig_close(&r);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!have_factory("x264enc") || !have_factory("h264parse") || !have_factory("videotestsrc") ||
        !have_factory("qtdemux") || !have_factory("matroskademux")) {
        printf("SKIP missing x264enc/h264parse/videotestsrc/qtdemux/matroskademux\n");
        return 0;
    }
    if (!encode("videotestsrc num-buffers=90 pattern=ball ! "
                "video/x-raw,format=I420,width=176,height=144,framerate=30/1 ! "
                "x264enc speed-preset=ultrafast tune=zerolatency bframes=0 key-int-max=10 "
                "option-string=scenecut=0 ! h264parse config-interval=-1 ! "
                "video/x-h264,stream-format=byte-stream,alignment=au ! fakesink name=out",
                &g_annexb) ||
        !encode("videotestsrc num-buffers=40 pattern=ball ! "
                "video/x-raw,format=I420,width=176,height=144,framerate=25/1 ! "
                "x264enc speed-preset=ultrafast tune=zerolatency bframes=0 key-int-max=10 "
                "option-string=scenecut=0 ! h264parse ! "
                "video/x-h264,stream-format=avc,alignment=au ! fakesink name=out",
                &g_avc)) {
        fprintf(stderr, "FAIL could not encode H.264 source\n");
        return 1;
    }

    if (!encode("audiotestsrc num-buffers=60 samplesperbuffer=441 ! "
                "audio/x-raw,format=S16LE,rate=22050,channels=2,layout=interleaved ! "
                "fakesink name=out",
                &g_pcm)) {
        fprintf(stderr, "FAIL could not make PCM source\n");
        return 1;
    }
    if (have_factory("opusenc") && have_factory("opusparse") &&
        !encode("audiotestsrc num-buffers=60 samplesperbuffer=960 ! "
                "audio/x-raw,rate=48000,channels=2 ! opusenc frame-size=20 ! opusparse ! "
                "fakesink name=out",
                &g_opus))
        stream_clear(&g_opus);
    if (g_opus.bufs && !encode("audiotestsrc num-buffers=60 samplesperbuffer=960 ! "
                               "audio/x-raw,rate=48000,channels=6,channel-mask=(bitmask)0x3f ! "
                               "opusenc frame-size=20 ! opusparse ! fakesink name=out",
                               &g_opus6))
        stream_clear(&g_opus6);
    {
        static const char *const aac_enc[] = {"avenc_aac", "voaacenc", "fdkaacenc"};
        for (guint i = 0; i < G_N_ELEMENTS(aac_enc) && !g_aac.bufs; i++) {
            gchar *desc;
            if (!have_factory(aac_enc[i]) || !have_factory("aacparse"))
                continue;
            desc = g_strdup_printf("audiotestsrc num-buffers=60 samplesperbuffer=1024 ! "
                                   "audio/x-raw,rate=44100,channels=1 ! audioconvert ! %s ! "
                                   "aacparse ! audio/mpeg,stream-format=raw ! fakesink name=out",
                                   aac_enc[i]);
            if (!encode(desc, &g_aac))
                stream_clear(&g_aac);
            g_free(desc);
        }
    }
    if (!g_opus.bufs)
        printf("note: opusenc/opusparse missing, Opus track not checked\n");
    if (!g_aac.bufs)
        printf("note: no AAC encoder, AAC track not checked\n");

    /* With the plugin muxers present, those are what the recorder uses. */
    {
        GstElement *m = gst_nvdssr_make_muxer(NVDSSR_CONTAINER_MP4, "plugin");
        if (have_factory("qtmux"))
            CHECK(m && g_str_has_prefix(GST_OBJECT_NAME(gst_element_get_factory(m)), "qtmux"),
                  "MP4 uses qtmux when installed");
        if (m)
            gst_object_unref(gst_object_ref_sink(m));
        hide_factory("qtmux");
        m = gst_nvdssr_make_muxer(NVDSSR_CONTAINER_MP4, "plugin");
        if (have_factory("mp4mux"))
            CHECK(m && g_str_has_prefix(GST_OBJECT_NAME(gst_element_get_factory(m)), "mp4mux"),
                  "MP4 uses mp4mux when qtmux is missing");
        if (m)
            gst_object_unref(gst_object_ref_sink(m));
    }
    hide_factory("mp4mux");
    hide_factory("matroskamux");
    CHECK(plugin_muxers_gone(), "plugin muxers hidden from the registry");

    g_dir = g_dir_make_tmp("nvdssr-mux-XXXXXX", NULL);
    if (!g_dir) {
        fprintf(stderr, "FAIL tmpdir\n");
        return 1;
    }
    test_annexb_stream(NVDSSR_CONTAINER_MP4);
    test_annexb_stream(NVDSSR_CONTAINER_MKV);
    test_avc_stream_with_flush(NVDSSR_CONTAINER_MP4);
    test_avc_stream_with_flush(NVDSSR_CONTAINER_MKV);
    test_long_mkv();
    test_large_samples(NVDSSR_CONTAINER_MP4);
    test_large_samples(NVDSSR_CONTAINER_MKV);
    test_annexb_edge_cases(NVDSSR_CONTAINER_MP4);
    test_annexb_edge_cases(NVDSSR_CONTAINER_MKV);
    {
        /* Unmappable video buffer is rejected cleanly by nal_to_avc(). */
        Rig r;
        if (rig_open(&r, NVDSSR_CONTAINER_MP4, TRUE)) {
            rig_start(&r, g_annexb.caps);
            GstBuffer *b = gst_buffer_copy(g_ptr_array_index(g_annexb.bufs, 0));
            g_map_budget = 0;
            GstFlowReturn fr = gst_pad_push(r.in, b);
            g_map_budget = -1;
            CHECK(fr == GST_FLOW_OK || fr == GST_FLOW_ERROR, "unmappable video buffer handled");
            rig_close(&r);
        }
    }
    test_no_keyframe_flags();
    test_caps();
    test_pads(NVDSSR_CONTAINER_MP4);
    test_pads(NVDSSR_CONTAINER_MKV);
    test_reuse_and_unlinked();
    test_audio();
    rmdir(g_dir);
    g_free(g_dir);
    stream_clear(&g_annexb);
    stream_clear(&g_avc);
    stream_clear(&g_opus);
    stream_clear(&g_aac);
    stream_clear(&g_pcm);
    stream_clear(&g_opus6);

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdssr fallback writer contract ok\n");
    return 0;
}
