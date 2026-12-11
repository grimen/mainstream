/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for gst-nvdssr recording history.
 *
 * Derived from frozen includes/gst-nvdssr.h:
 *  - NvDsSRStart: "startTime specifies the seconds before the current time
 *    ... If current time is t1, content from t1 - startTime to t1 + duration
 *    will be saved to file." startTime "should be less than video cache size",
 *    so history is bounded by NvDsSRInitParams.cacheSize ("applies to video
 *    and audio").
 *  - NvDsSRContext.gotKeyFrame: "flag to check the key frame" — a clip starts
 *    on a key frame, so the file is decodable from its first sample.
 *  - NvDsSRRecordingInfo: sessionId / filename / dirpath / duration (ms) /
 *    containerType / width / height / containsVideo / containsAudio /
 *    channels / samplingRate; callback gets the userData given to Start.
 *  - defaultDuration: recording stops by itself when Start gets duration 0.
 * and from the Apache call sites that re-arm Start after each clip
 * (apps/common deepstream_source_bin.c smart_record_event_generator).
 *
 * Encoded H.264 is produced once (x264enc, GOP 15 @ 30 fps) and fed through
 * appsrc so stream time — not wall clock — decides what is "in the past".
 * The clip is inspected by demuxing it (qtdemux / matroskademux).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

#include "gst-nvdssr.h"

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

#define FPS 30
#define GOP 15
#define N_FRAMES 180
#define FRAME_NS (GST_SECOND / FPS)

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

/* ---------- encoded source material ---------- */

/*
 * Buffers keep the encoder's own timestamps and segment: x264enc stamps PTS
 * from 1000 h with a matching segment, audio starts at 0. Only running time
 * puts the two on one timeline, as in a real pipeline.
 */
typedef struct {
    GstCaps *caps;
    GstSegment segment;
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
        else if (GST_EVENT_TYPE(ev) == GST_EVENT_SEGMENT) {
            gst_event_copy_segment(ev, &s->segment);
        }
    }
    return GST_PAD_PROBE_OK;
}

static GstClockTime stream_rt(const Stream *s, GstBuffer *b)
{
    return gst_segment_to_running_time(&s->segment, GST_FORMAT_TIME, GST_BUFFER_PTS(b));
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
    gst_segment_init(&s->segment, GST_FORMAT_TIME);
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

static Stream g_video;
static Stream g_audio;

/* ---------- clip inspection ---------- */

typedef struct {
    guint n;
    GstClockTime first_pts;
    GstClockTime end;
    gboolean first_is_delta;
} Track;

typedef struct {
    GstElement *pipe;
    Track video;
    Track audio;
} Clip;

static GstPadProbeReturn track_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Track *t = user;
    GstBuffer *b = GST_PAD_PROBE_INFO_BUFFER(info);
    GstClockTime pts = GST_BUFFER_PTS(b);
    GstClockTime end;
    (void)pad;
    if (t->n == 0) {
        t->first_pts = pts;
        t->first_is_delta = GST_BUFFER_FLAG_IS_SET(b, GST_BUFFER_FLAG_DELTA_UNIT);
    }
    t->n++;
    if (GST_CLOCK_TIME_IS_VALID(pts)) {
        end = pts + (GST_BUFFER_DURATION_IS_VALID(b) ? GST_BUFFER_DURATION(b) : 0);
        if (!GST_CLOCK_TIME_IS_VALID(t->end) || end > t->end)
            t->end = end;
    }
    return GST_PAD_PROBE_OK;
}

static void demux_pad_added(GstElement *demux, GstPad *pad, gpointer user)
{
    Clip *c = user;
    GstCaps *caps = gst_pad_get_current_caps(pad);
    const gchar *name = caps ? gst_structure_get_name(gst_caps_get_structure(caps, 0)) : "";
    GstElement *sink = gst_element_factory_make("fakesink", NULL);
    GstPad *spad;
    Track *t = g_str_has_prefix(name, "video/") ? &c->video : &c->audio;
    (void)demux;
    g_object_set(sink, "sync", FALSE, NULL);
    gst_bin_add(GST_BIN(c->pipe), sink);
    gst_element_sync_state_with_parent(sink);
    spad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(spad, GST_PAD_PROBE_TYPE_BUFFER, track_probe, t, NULL);
    gst_pad_link(pad, spad);
    gst_object_unref(spad);
    if (caps)
        gst_caps_unref(caps);
}

static gboolean inspect_clip(const char *path, Clip *c)
{
    gboolean mkv = g_str_has_suffix(path, ".mkv");
    GstElement *src, *demux;
    GstBus *bus;
    GstMessage *m;
    gboolean ok;

    memset(c, 0, sizeof(*c));
    c->video.first_pts = c->video.end = GST_CLOCK_TIME_NONE;
    c->audio.first_pts = c->audio.end = GST_CLOCK_TIME_NONE;
    c->pipe = gst_pipeline_new(NULL);
    src = gst_element_factory_make("filesrc", NULL);
    demux = gst_element_factory_make(mkv ? "matroskademux" : "qtdemux", NULL);
    if (!src || !demux)
        return FALSE;
    g_object_set(src, "location", path, NULL);
    gst_bin_add_many(GST_BIN(c->pipe), src, demux, NULL);
    gst_element_link(src, demux);
    g_signal_connect(demux, "pad-added", G_CALLBACK(demux_pad_added), c);
    gst_element_set_state(c->pipe, GST_STATE_PLAYING);
    bus = gst_element_get_bus(c->pipe);
    m = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    ok = m && GST_MESSAGE_TYPE(m) == GST_MESSAGE_EOS;
    if (m)
        gst_message_unref(m);
    gst_object_unref(bus);
    gst_element_set_state(c->pipe, GST_STATE_NULL);
    gst_object_unref(c->pipe);
    c->pipe = NULL;
    return ok;
}

static double track_seconds(const Track *t)
{
    if (!t->n || !GST_CLOCK_TIME_IS_VALID(t->first_pts) || !GST_CLOCK_TIME_IS_VALID(t->end))
        return 0.0;
    return (double)(t->end - t->first_pts) / GST_SECOND;
}

/* ---------- recording harness ---------- */

typedef struct {
    GMutex lock;
    guint calls;
    gpointer user_data;
    NvDsSRRecordingInfo info;
    gchar *filename;
    gchar *dirpath;
    gchar *path;
} RecCb;

static gpointer rec_cb(NvDsSRRecordingInfo *info, gpointer user)
{
    RecCb *cb = user;
    g_mutex_lock(&cb->lock);
    cb->calls++;
    cb->user_data = user;
    cb->info = *info;
    g_free(cb->filename);
    g_free(cb->dirpath);
    g_free(cb->path);
    cb->filename = g_strdup(info->filename);
    cb->dirpath = g_strdup(info->dirpath);
    cb->path = g_build_filename(info->dirpath ? info->dirpath : ".", info->filename, NULL);
    cb->info.filename = cb->filename;
    cb->info.dirpath = cb->dirpath;
    g_mutex_unlock(&cb->lock);
    return NULL;
}

typedef struct {
    NvDsSRContext *ctx;
    GstElement *pipe;
    GstElement *vsrc;
    GstElement *asrc;
    guint vpos;
    guint apos;
    RecCb cb;
} Rig;

static void pump(Rig *r, guint ms)
{
    GstBus *bus = gst_element_get_bus(r->pipe);
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    while (g_get_monotonic_time() < end) {
        GstMessage *m = gst_bus_timed_pop_filtered(bus, 10 * GST_MSECOND, GST_MESSAGE_ERROR);
        while (g_main_context_iteration(NULL, FALSE))
            ;
        if (!m)
            continue;
        {
            GError *err = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(m, &err, &dbg);
            fprintf(stderr, "pipeline error: %s (%s)\n", err ? err->message : "?", dbg ? dbg : "");
            g_clear_error(&err);
            g_free(dbg);
            g_fail++;
        }
        gst_message_unref(m);
    }
    gst_object_unref(bus);
}

static void push(GstElement *src, const Stream *s, GstBuffer *b)
{
    GstFlowReturn ret;
    GstSample *sample = gst_sample_new(b, s->caps, &s->segment, NULL);
    g_signal_emit_by_name(src, "push-sample", sample, &ret);
    gst_sample_unref(sample);
}

static GstElement *make_appsrc(GstCaps *caps)
{
    GstElement *src = gst_element_factory_make("appsrc", NULL);
    g_object_set(src, "caps", caps, "format", GST_FORMAT_TIME, "is-live", FALSE, "max-bytes",
                 (guint64)0, "block", FALSE, "handle-segment-change", TRUE, NULL);
    return src;
}

static gboolean rig_open(Rig *r, NvDsSRContainerType container, guint cache, guint def_dur,
                         const char *dir, gboolean with_audio)
{
    NvDsSRInitParams params = {0};
    GstPad *pad;

    memset(r, 0, sizeof(*r));
    g_mutex_init(&r->cb.lock);
    params.containerType = container;
    params.cacheSize = cache;
    params.defaultDuration = def_dur;
    params.fileNamePrefix = (gchar *)"hist";
    params.dirpath = (gchar *)dir;
    params.callback = rec_cb;
    if (NvDsSRCreate(&r->ctx, &params) != NVDSSR_STATUS_OK || !r->ctx) {
        CHECK(0, "NvDsSRCreate");
        return FALSE;
    }
    r->pipe = gst_pipeline_new(NULL);
    r->vsrc = make_appsrc(g_video.caps);
    gst_bin_add_many(GST_BIN(r->pipe), r->vsrc, r->ctx->recordbin, NULL);
    pad = gst_element_get_static_pad(r->vsrc, "src");
    {
        GstPad *sink = gst_element_get_static_pad(r->ctx->recordbin, "sink");
        CHECK(gst_pad_link(pad, sink) == GST_PAD_LINK_OK, "link video to recordbin sink");
        gst_object_unref(sink);
    }
    gst_object_unref(pad);
    if (with_audio) {
        r->asrc = make_appsrc(g_audio.caps);
        gst_bin_add(GST_BIN(r->pipe), r->asrc);
        pad = gst_element_get_static_pad(r->asrc, "src");
        {
            GstPad *sink = gst_element_get_static_pad(r->ctx->recordbin, "asink");
            CHECK(gst_pad_link(pad, sink) == GST_PAD_LINK_OK, "link audio to recordbin asink");
            gst_object_unref(sink);
        }
        gst_object_unref(pad);
    }
    CHECK(gst_element_set_state(r->pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    return TRUE;
}

/* Push video frames [vpos, upto) and the audio covering the same running time. */
static void feed(Rig *r, guint upto)
{
    for (; r->vpos < upto && r->vpos < g_video.bufs->len; r->vpos++) {
        GstBuffer *vb = g_ptr_array_index(g_video.bufs, r->vpos);
        GstClockTime vend = stream_rt(&g_video, vb) + FRAME_NS;
        if (r->asrc) {
            while (r->apos < g_audio.bufs->len) {
                GstBuffer *ab = g_ptr_array_index(g_audio.bufs, r->apos);
                if (stream_rt(&g_audio, ab) >= vend)
                    break;
                push(r->asrc, &g_audio, ab);
                r->apos++;
            }
        }
        push(r->vsrc, &g_video, vb);
    }
    /* Let appsrc drain into the record bin before the caller acts on "now". */
    pump(r, 300);
}

static guint wait_callback(Rig *r, guint calls, guint ms)
{
    guint got = 0;
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    while (g_get_monotonic_time() < end) {
        pump(r, 20);
        g_mutex_lock(&r->cb.lock);
        got = r->cb.calls;
        g_mutex_unlock(&r->cb.lock);
        if (got >= calls)
            break;
    }
    return got;
}

static void rig_close(Rig *r)
{
    if (r->pipe) {
        gst_element_set_state(r->pipe, GST_STATE_NULL);
    }
    if (r->ctx)
        CHECK(NvDsSRDestroy(r->ctx) == NVDSSR_STATUS_OK, "NvDsSRDestroy");
    if (r->pipe)
        gst_object_unref(r->pipe);
    if (r->cb.path)
        unlink(r->cb.path);
    g_free(r->cb.filename);
    g_free(r->cb.dirpath);
    g_free(r->cb.path);
    g_mutex_clear(&r->cb.lock);
}

/* ---------- tests ---------- */

/*
 * t1 = PTS of the last frame fed before Start. The clip must begin on a key
 * frame no earlier than t1 - window and less than one GOP after it, then run
 * up to Stop: post_frames + window * FPS frames, minus up to one GOP.
 */
static void check_history(const char *what, const Clip *c, guint post_frames, guint window_s)
{
    guint lo = post_frames + window_s * FPS - GOP;
    guint hi = post_frames + window_s * FPS + 2;
    fprintf(stderr, "%s: video frames=%u (expect %u..%u) first_delta=%d span=%.3fs\n", what,
            c->video.n, lo, hi, c->video.first_is_delta, track_seconds(&c->video));
    CHECK(c->video.n > 0, "%s: clip has video", what);
    CHECK(!c->video.first_is_delta, "%s: clip starts on a key frame", what);
    CHECK(c->video.n >= lo, "%s: clip holds startTime of history before Start (%u < %u frames)",
          what, c->video.n, lo);
    CHECK(c->video.n <= hi, "%s: clip holds no more than the requested history (%u > %u frames)",
          what, c->video.n, hi);
}

static void test_start_in_past(NvDsSRContainerType container, const char *dir)
{
    const char *what = container == NVDSSR_CONTAINER_MKV ? "past/mkv" : "past/mp4";
    Rig r;
    NvDsSRSessionId sid = 0;
    Clip c;
    /* t1 = frame 96 (3.2 s, mid-GOP); startTime 2 s → first key frame in [1.2 s, 1.7 s). */
    const guint pre = 97, post = 53, start_s = 2;

    if (!rig_open(&r, container, 5, 30, dir, FALSE))
        return;
    feed(&r, pre);
    CHECK(NvDsSRStart(r.ctx, &sid, start_s, 30, &r.cb) == NVDSSR_STATUS_OK, "%s: Start", what);
    feed(&r, pre + post);
    CHECK(NvDsSRStop(r.ctx, sid) == NVDSSR_STATUS_OK, "%s: Stop", what);
    CHECK(wait_callback(&r, 1, 5000) == 1, "%s: completion callback", what);
    if (r.cb.path && inspect_clip(r.cb.path, &c))
        check_history(what, &c, post, start_s);
    else
        CHECK(0, "%s: clip readable", what);
    rig_close(&r);
}

static void test_history_bounded_by_cache(const char *dir)
{
    const char *what = "cache-bound";
    Rig r;
    NvDsSRSessionId sid = 0;
    Clip c;
    /* cacheSize 1 s but startTime 4 s: only ~1 s of history can exist. */
    const guint pre = 97, post = 53;

    if (!rig_open(&r, NVDSSR_CONTAINER_MP4, 1, 30, dir, FALSE))
        return;
    feed(&r, pre);
    CHECK(NvDsSRStart(r.ctx, &sid, 4, 30, &r.cb) == NVDSSR_STATUS_OK, "%s: Start", what);
    feed(&r, pre + post);
    CHECK(NvDsSRStop(r.ctx, sid) == NVDSSR_STATUS_OK, "%s: Stop", what);
    CHECK(wait_callback(&r, 1, 5000) == 1, "%s: completion callback", what);
    if (r.cb.path && inspect_clip(r.cb.path, &c))
        check_history(what, &c, post, 1);
    else
        CHECK(0, "%s: clip readable", what);
    rig_close(&r);
}

static void test_callback_info(NvDsSRContainerType container, const char *dir)
{
    const gboolean mkv = container == NVDSSR_CONTAINER_MKV;
    const char *what = mkv ? "callback/mkv" : "callback/mp4";
    const char *ext = mkv ? ".mkv" : ".mp4";
    Rig r;
    NvDsSRSessionId sid = 12345;
    Clip c;
    double span;

    if (!rig_open(&r, container, 5, 30, dir, FALSE))
        return;
    feed(&r, 60);
    CHECK(NvDsSRStart(r.ctx, &sid, 1, 30, &r.cb) == NVDSSR_STATUS_OK, "%s: Start", what);
    CHECK(r.ctx->recordOn, "%s: recordOn after Start", what);
    CHECK(NvDsSRStart(r.ctx, &sid, 1, 30, &r.cb) == NVDSSR_STATUS_INVALID_OP,
          "%s: second Start while recording is INVALID_OP", what);
    feed(&r, 120);
    CHECK(NvDsSRStop(r.ctx, sid) == NVDSSR_STATUS_OK, "%s: Stop", what);
    CHECK(!r.ctx->recordOn, "%s: recordOn cleared by Stop", what);
    CHECK(wait_callback(&r, 1, 5000) == 1, "%s: exactly one completion callback", what);
    g_mutex_lock(&r.cb.lock);
    CHECK(r.cb.user_data == &r.cb, "%s: callback gets Start userData", what);
    CHECK(r.cb.info.ctx == r.ctx, "%s: info.ctx", what);
    CHECK(r.cb.info.sessionId == sid, "%s: info.sessionId (%u) == Start sessionId (%u)", what,
          r.cb.info.sessionId, sid);
    CHECK(r.cb.info.containerType == container, "%s: info.containerType", what);
    CHECK(r.cb.dirpath && strcmp(r.cb.dirpath, dir) == 0, "%s: info.dirpath", what);
    CHECK(r.cb.filename && !strchr(r.cb.filename, '/') && g_str_has_prefix(r.cb.filename, "hist") &&
              g_str_has_suffix(r.cb.filename, ext),
          "%s: info.filename is <prefix>...%s without dir (%s)", what, ext,
          r.cb.filename ? r.cb.filename : "(null)");
    CHECK(r.cb.info.width == 160 && r.cb.info.height == 120, "%s: info width/height %ux%u", what,
          r.cb.info.width, r.cb.info.height);
    CHECK(r.cb.info.containsVideo, "%s: info.containsVideo", what);
    CHECK(!r.cb.info.containsAudio, "%s: !info.containsAudio for video-only", what);
    g_mutex_unlock(&r.cb.lock);
    if (r.cb.path && inspect_clip(r.cb.path, &c)) {
        span = track_seconds(&c.video);
        fprintf(stderr, "%s: duration %" G_GUINT64_FORMAT " ms, demuxed span %.3f s\n", what,
                r.cb.info.duration, span);
        CHECK(r.cb.info.duration > 0 && (double)r.cb.info.duration / 1000.0 > span - 0.1 &&
                  (double)r.cb.info.duration / 1000.0 < span + 0.1,
              "%s: info.duration (ms) matches the clip", what);
    }
    else
        CHECK(0, "%s: clip readable", what);
    rig_close(&r);
}

static void test_audio_video_history(NvDsSRContainerType container, const char *dir)
{
    const char *what = container == NVDSSR_CONTAINER_MKV ? "av/mkv" : "av/mp4";
    Rig r;
    NvDsSRSessionId sid = 0;
    Clip c;
    const guint pre = 97, post = 53, start_s = 2;

    if (!rig_open(&r, container, 5, 30, dir, TRUE))
        return;
    feed(&r, pre);
    CHECK(NvDsSRStart(r.ctx, &sid, start_s, 30, &r.cb) == NVDSSR_STATUS_OK, "%s: Start", what);
    feed(&r, pre + post);
    CHECK(NvDsSRStop(r.ctx, sid) == NVDSSR_STATUS_OK, "%s: Stop", what);
    CHECK(wait_callback(&r, 1, 5000) == 1, "%s: completion callback", what);
    g_mutex_lock(&r.cb.lock);
    CHECK(r.cb.info.containsVideo && r.cb.info.containsAudio, "%s: info contains video+audio",
          what);
    CHECK(r.cb.info.channels == 2 && r.cb.info.samplingRate == 48000,
          "%s: info channels/samplingRate %u/%u", what, r.cb.info.channels, r.cb.info.samplingRate);
    g_mutex_unlock(&r.cb.lock);
    if (r.cb.path && inspect_clip(r.cb.path, &c)) {
        double vs = track_seconds(&c.video), as = track_seconds(&c.audio);
        check_history(what, &c, post, start_s);
        fprintf(stderr, "%s: audio buffers=%u span=%.3fs video span=%.3fs\n", what, c.audio.n, as,
                vs);
        CHECK(c.audio.n > 0, "%s: clip has audio", what);
        CHECK(as > vs - 0.25 && as < vs + 0.25,
              "%s: audio history matches video (audio %.3fs vs video %.3fs)", what, as, vs);
    }
    else
        CHECK(0, "%s: clip readable", what);
    rig_close(&r);
}

static void test_rearm_and_default_duration(const char *dir)
{
    const char *what = "rearm";
    Rig r;
    NvDsSRSessionId sid = 0;
    Clip c;
    gchar *first = NULL;
    gint64 t0;
    guint calls;

    if (!rig_open(&r, NVDSSR_CONTAINER_MP4, 5, 1, dir, FALSE))
        return;
    feed(&r, 40);
    CHECK(NvDsSRStart(r.ctx, &sid, 1, 30, &r.cb) == NVDSSR_STATUS_OK, "%s: Start #1", what);
    feed(&r, 70);
    CHECK(NvDsSRStop(r.ctx, sid) == NVDSSR_STATUS_OK, "%s: Stop #1", what);
    CHECK(wait_callback(&r, 1, 5000) == 1, "%s: callback #1", what);
    first = g_strdup(r.cb.path);
    if (first && inspect_clip(first, &c))
        CHECK(c.video.n > 0 && !c.video.first_is_delta, "%s: clip #1 valid, key frame first", what);
    else
        CHECK(0, "%s: clip #1 readable", what);

    /* Re-arm as deepstream_source_bin.c does; duration 0 → defaultDuration (1 s) stops it. */
    feed(&r, 107);
    t0 = g_get_monotonic_time();
    CHECK(NvDsSRStart(r.ctx, &sid, 1, 0, &r.cb) == NVDSSR_STATUS_OK, "%s: Start #2", what);
    feed(&r, 150);
    calls = wait_callback(&r, 2, 6000);
    CHECK(calls == 2, "%s: defaultDuration stops recording #2 without NvDsSRStop", what);
    CHECK(g_get_monotonic_time() - t0 >= 900 * 1000, "%s: auto-stop not before defaultDuration",
          what);
    CHECK(!r.ctx->recordOn, "%s: recordOn cleared by auto-stop", what);
    CHECK(r.cb.path && first && strcmp(r.cb.path, first) != 0, "%s: new file per recording", what);
    if (calls == 2 && r.cb.path && inspect_clip(r.cb.path, &c)) {
        fprintf(stderr, "%s: clip #2 frames=%u first_delta=%d\n", what, c.video.n,
                c.video.first_is_delta);
        CHECK(c.video.n > 0 && !c.video.first_is_delta, "%s: clip #2 valid, key frame first", what);
        /* history: t1 = frame 106 (3.533 s); 1 s back → key frame at 3.0 s (frame 90). */
        CHECK(c.video.n >= 150 - 90 - 2, "%s: clip #2 includes 1 s of history (%u frames)", what,
              c.video.n);
    }
    else if (calls == 2)
        CHECK(0, "%s: clip #2 readable", what);
    if (first)
        unlink(first);
    g_free(first);
    rig_close(&r);
}

/*
 * --no-plugin-muxers: run the same contract as on a host without the
 * gst-plugins-good muxers (qtmux / mp4mux / matroskamux). Their registry
 * features are removed; the demuxers that inspect the clip stay.
 */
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

int main(int argc, char **argv)
{
    gchar *dir, *vdesc;
    gboolean audio;
    gboolean no_plugin_muxers;

    gst_init(&argc, &argv);
    no_plugin_muxers = argc > 1 && strcmp(argv[1], "--no-plugin-muxers") == 0;
    if (!have_factory("x264enc") || !have_factory("h264parse") || !have_factory("videotestsrc") ||
        !have_factory("appsrc") || !have_factory("qtdemux") || !have_factory("matroskademux") ||
        (!no_plugin_muxers && (!have_factory("qtmux") || !have_factory("matroskamux")))) {
        printf("SKIP missing x264enc/h264parse/videotestsrc/appsrc/qtmux/matroskamux/demuxers\n");
        return 0;
    }
    vdesc = g_strdup_printf("videotestsrc num-buffers=%d pattern=ball ! "
                            "video/x-raw,format=I420,width=160,height=120,framerate=%d/1 ! "
                            "x264enc speed-preset=ultrafast tune=zerolatency bframes=0 "
                            "key-int-max=%d option-string=scenecut=0 ! h264parse ! "
                            "video/x-h264,stream-format=avc,alignment=au ! fakesink name=out",
                            N_FRAMES, FPS, GOP);
    if (!encode(vdesc, &g_video)) {
        g_free(vdesc);
        fprintf(stderr, "FAIL could not encode H.264 source\n");
        return 1;
    }
    g_free(vdesc);
    audio = have_factory("opusenc") && have_factory("opusparse") &&
            encode("audiotestsrc num-buffers=300 samplesperbuffer=960 ! "
                   "audio/x-raw,rate=48000,channels=2 ! opusenc frame-size=20 ! opusparse ! "
                   "fakesink name=out",
                   &g_audio);

    if (no_plugin_muxers) {
        hide_factory("qtmux");
        hide_factory("mp4mux");
        hide_factory("matroskamux");
        CHECK(!have_factory("qtmux") && !have_factory("mp4mux") && !have_factory("matroskamux"),
              "plugin muxers hidden from the registry");
    }

    dir = g_dir_make_tmp("nvdssr-hist-XXXXXX", NULL);
    if (!dir) {
        fprintf(stderr, "FAIL tmpdir\n");
        return 1;
    }
    test_start_in_past(NVDSSR_CONTAINER_MP4, dir);
    test_start_in_past(NVDSSR_CONTAINER_MKV, dir);
    test_history_bounded_by_cache(dir);
    test_callback_info(NVDSSR_CONTAINER_MKV, dir);
    test_callback_info(NVDSSR_CONTAINER_MP4, dir);
    if (audio) {
        test_audio_video_history(NVDSSR_CONTAINER_MKV, dir);
        test_audio_video_history(NVDSSR_CONTAINER_MP4, dir);
    }
    else
        printf("note: opusenc/opusparse missing, audio+video history not checked\n");
    test_rearm_and_default_duration(dir);
    rmdir(dir);
    g_free(dir);
    stream_clear(&g_video);
    stream_clear(&g_audio);

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdssr history contract ok\n");
    return 0;
}
