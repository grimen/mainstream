/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for the gst-nvdssr recording life cycle around the edges.
 *
 * Derived from frozen includes/gst-nvdssr.h and the public smart-record
 * documentation / Apache call sites:
 *  - NvDsSRContext.resetDone "flag to check if encodebin is reset": after a
 *    Stop it becomes TRUE again, and the Apache sample app
 *    (deepstream_test_sr_app.c graceful_shutdown) waits on exactly that, also
 *    when Stop came before any frame was recorded; Start is then accepted
 *    again (deepstream_source_bin.c re-arms Start after each clip).
 *  - NvDsSRStart startTime is "seconds before the current time"; 0 is a valid
 *    request; Start may come before the stream has produced anything.
 *  - Recording begins on a key frame (NvDsSRContext.gotKeyFrame).
 *  - smart-rec-dir-path: "By default, the current directory is used."
 *  - The record bin is a sink: when the upstream stream ends, recording or
 *    not, the pipeline still reaches EOS; an active recording is finalized
 *    and reported through the callback.
 *  - NvDsSRDestroy on an active recording finalizes it (the callback is
 *    delivered) and cancels a pending duration stop.
 *  - NvDsSRInitParams.cacheSize "applies to video and audio": an audio-only
 *    record bin records audio history (containsAudio, !containsVideo).
 *  - NVDSSR_STATUS_ERROR when the record bin can't be built.
 *
 * Run with --no-plugin-muxers to repeat the cases with the in-tree MP4/MKV
 * writer instead of qtmux / matroskamux.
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

static gchar *g_dir;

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
    /* Load the plugin first, or loading it later re-registers the feature. */
    loaded = gst_plugin_feature_load(f);
    if (loaded) {
        gst_object_unref(f);
        f = loaded;
    }
    gst_registry_remove_feature(gst_registry_get(), f);
    gst_object_unref(f);
}

/* ---------- encoded source material ---------- */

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
    else {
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

static gboolean encode(const char *desc, Stream *s)
{
    GstElement *pipe = gst_parse_launch(desc, NULL);
    GstElement *sink;
    GstPad *pad;
    GstBus *bus;
    GstMessage *m;
    gboolean ok;

    s->caps = NULL;
    gst_segment_init(&s->segment, GST_FORMAT_TIME);
    s->bufs = g_ptr_array_new_with_free_func((GDestroyNotify)gst_buffer_unref);
    if (!pipe)
        return FALSE;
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
    GstElement *pipe;
    guint video;
    guint audio;
    gboolean first_video_delta;
} Clip;

static GstPadProbeReturn clip_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Clip *c = user;
    GstCaps *caps = gst_pad_get_current_caps(pad);
    gboolean video =
        caps && g_str_has_prefix(gst_structure_get_name(gst_caps_get_structure(caps, 0)), "video/");
    if (video) {
        if (c->video++ == 0)
            c->first_video_delta =
                GST_BUFFER_FLAG_IS_SET(GST_PAD_PROBE_INFO_BUFFER(info), GST_BUFFER_FLAG_DELTA_UNIT);
    }
    else {
        c->audio++;
    }
    if (caps)
        gst_caps_unref(caps);
    return GST_PAD_PROBE_OK;
}

static void clip_pad_added(GstElement *demux, GstPad *pad, gpointer user)
{
    Clip *c = user;
    GstElement *sink = gst_element_factory_make("fakesink", NULL);
    GstPad *spad;
    (void)demux;
    g_object_set(sink, "sync", FALSE, NULL);
    gst_bin_add(GST_BIN(c->pipe), sink);
    gst_element_sync_state_with_parent(sink);
    spad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(spad, GST_PAD_PROBE_TYPE_BUFFER, clip_probe, c, NULL);
    gst_pad_link(pad, spad);
    gst_object_unref(spad);
}

static gboolean clip_read(const char *path, Clip *c)
{
    GstElement *src, *demux;
    GstBus *bus;
    GstMessage *m;
    gboolean ok;

    memset(c, 0, sizeof(*c));
    if (!path || !g_file_test(path, G_FILE_TEST_IS_REGULAR))
        return FALSE;
    c->pipe = gst_pipeline_new(NULL);
    src = gst_element_factory_make("filesrc", NULL);
    demux = gst_element_factory_make(g_str_has_suffix(path, ".mkv") ? "matroskademux" : "qtdemux",
                                     NULL);
    g_object_set(src, "location", path, NULL);
    gst_bin_add_many(GST_BIN(c->pipe), src, demux, NULL);
    gst_element_link(src, demux);
    g_signal_connect(demux, "pad-added", G_CALLBACK(clip_pad_added), c);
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

/* ---------- recording harness ---------- */

typedef struct {
    GMutex lock;
    guint calls;
    NvDsSRRecordingInfo info;
    gchar *filename;
    gchar *path;
} RecCb;

static gpointer rec_cb(NvDsSRRecordingInfo *info, gpointer user)
{
    RecCb *cb = user;
    g_mutex_lock(&cb->lock);
    cb->calls++;
    cb->info = *info;
    g_free(cb->filename);
    g_free(cb->path);
    cb->filename = g_strdup(info->filename);
    cb->path = g_build_filename(info->dirpath ? info->dirpath : ".", info->filename, NULL);
    cb->info.filename = cb->filename;
    cb->info.dirpath = NULL;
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
        if (m) {
            GError *err = NULL;
            gst_message_parse_error(m, &err, NULL);
            fprintf(stderr, "pipeline error: %s\n", err ? err->message : "?");
            g_clear_error(&err);
            g_fail++;
            gst_message_unref(m);
        }
    }
    gst_object_unref(bus);
}

static gboolean wait_eos(Rig *r, guint ms)
{
    GstBus *bus = gst_element_get_bus(r->pipe);
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    gboolean eos = FALSE;
    while (!eos && g_get_monotonic_time() < end) {
        GstMessage *m = gst_bus_timed_pop_filtered(bus, 10 * GST_MSECOND, GST_MESSAGE_EOS);
        while (g_main_context_iteration(NULL, FALSE))
            ;
        if (m) {
            eos = TRUE;
            gst_message_unref(m);
        }
    }
    gst_object_unref(bus);
    return eos;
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

static void link_src(Rig *r, GstElement *src, const char *sinkname)
{
    GstPad *pad = gst_element_get_static_pad(src, "src");
    GstPad *sink = gst_element_get_static_pad(r->ctx->recordbin, sinkname);
    CHECK(gst_pad_link(pad, sink) == GST_PAD_LINK_OK, "link to recordbin %s", sinkname);
    gst_object_unref(sink);
    gst_object_unref(pad);
}

static gboolean rig_open(Rig *r, NvDsSRContainerType container, const char *dir, gboolean video,
                         gboolean audio, gboolean play)
{
    NvDsSRInitParams params = {0};

    memset(r, 0, sizeof(*r));
    g_mutex_init(&r->cb.lock);
    params.containerType = container;
    params.cacheSize = 5;
    params.defaultDuration = 30;
    params.fileNamePrefix = (gchar *)"life";
    params.dirpath = (gchar *)dir;
    params.callback = rec_cb;
    if (NvDsSRCreate(&r->ctx, &params) != NVDSSR_STATUS_OK || !r->ctx) {
        CHECK(0, "NvDsSRCreate");
        return FALSE;
    }
    r->pipe = gst_pipeline_new(NULL);
    gst_bin_add(GST_BIN(r->pipe), r->ctx->recordbin);
    if (video) {
        r->vsrc = make_appsrc(g_video.caps);
        gst_bin_add(GST_BIN(r->pipe), r->vsrc);
        link_src(r, r->vsrc, "sink");
    }
    if (audio) {
        r->asrc = make_appsrc(g_audio.caps);
        gst_bin_add(GST_BIN(r->pipe), r->asrc);
        link_src(r, r->asrc, "asink");
    }
    if (play)
        CHECK(gst_element_set_state(r->pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
              "PLAYING");
    return TRUE;
}

static void feed_video(Rig *r, guint upto, gboolean strip_pts)
{
    for (; r->vpos < upto && r->vpos < g_video.bufs->len; r->vpos++) {
        GstBuffer *b = g_ptr_array_index(g_video.bufs, r->vpos);
        if (strip_pts) {
            b = gst_buffer_copy(b);
            GST_BUFFER_PTS(b) = GST_BUFFER_DTS(b) = GST_CLOCK_TIME_NONE;
            push(r->vsrc, &g_video, b);
            gst_buffer_unref(b);
        }
        else {
            push(r->vsrc, &g_video, b);
        }
    }
    pump(r, 300);
}

static void feed_audio(Rig *r, guint upto, gboolean strip_pts)
{
    for (; r->apos < upto && r->apos < g_audio.bufs->len; r->apos++) {
        GstBuffer *b = g_ptr_array_index(g_audio.bufs, r->apos);
        if (strip_pts) {
            b = gst_buffer_copy(b);
            GST_BUFFER_PTS(b) = GST_BUFFER_DTS(b) = GST_CLOCK_TIME_NONE;
            push(r->asrc, &g_audio, b);
            gst_buffer_unref(b);
        }
        else {
            push(r->asrc, &g_audio, b);
        }
    }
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

static gboolean wait_reset_done(Rig *r, guint ms)
{
    gint64 end = g_get_monotonic_time() + (gint64)ms * 1000;
    gboolean done = FALSE;
    while (!done && g_get_monotonic_time() < end) {
        pump(r, 20);
        g_mutex_lock(&r->ctx->flowLock);
        done = r->ctx->resetDone;
        g_mutex_unlock(&r->ctx->flowLock);
    }
    return done;
}

static void rig_close(Rig *r)
{
    if (r->pipe)
        gst_element_set_state(r->pipe, GST_STATE_NULL);
    if (r->ctx)
        CHECK(NvDsSRDestroy(r->ctx) == NVDSSR_STATUS_OK, "NvDsSRDestroy");
    if (r->pipe)
        gst_object_unref(r->pipe);
    g_free(r->cb.filename);
    g_free(r->cb.path);
    g_mutex_clear(&r->cb.lock);
}

static const char *ext(NvDsSRContainerType c)
{
    return c == NVDSSR_CONTAINER_MKV ? "mkv" : "mp4";
}

/* ---------- tests ---------- */

/*
 * Start before any frame (empty cache, startTime 0), Stop with nothing
 * recorded: the bin resets so the next Start is accepted, and that clip
 * starts on the first key frame that arrives after Start.
 */
static void test_stop_before_frames(NvDsSRContainerType container)
{
    const char *what = container == NVDSSR_CONTAINER_MKV ? "empty-stop/mkv" : "empty-stop/mp4";
    Rig r;
    NvDsSRSessionId sid = 0;
    Clip c;
    guint calls;

    if (!rig_open(&r, container, g_dir, TRUE, FALSE, TRUE))
        return;
    pump(&r, 100);
    CHECK(NvDsSRStart(r.ctx, &sid, 0, 30, &r.cb) == NVDSSR_STATUS_OK,
          "%s: Start with startTime 0 before any frame", what);
    CHECK(NvDsSRStop(r.ctx, sid) == NVDSSR_STATUS_OK, "%s: Stop", what);
    CHECK(wait_reset_done(&r, 5000), "%s: resetDone after Stop with nothing recorded", what);
    pump(&r, 100);
    calls = r.cb.calls;
    CHECK(NvDsSRStart(r.ctx, &sid, 0, 30, &r.cb) == NVDSSR_STATUS_OK, "%s: Start again", what);
    /* Begin mid-GOP: frames before the next key frame are not recorded. */
    r.vpos = 5;
    feed_video(&r, 5 + 2 * GOP + 5, FALSE);
    CHECK(NvDsSRStop(r.ctx, sid) == NVDSSR_STATUS_OK, "%s: Stop #2", what);
    CHECK(wait_callback(&r, calls + 1, 5000) == calls + 1, "%s: callback for clip #2", what);
    CHECK(wait_reset_done(&r, 5000), "%s: resetDone after clip #2", what);
    if (clip_read(r.cb.path, &c)) {
        CHECK(!c.first_video_delta, "%s: clip starts on a key frame", what);
        CHECK(c.video == GOP + 10,
              "%s: clip has the frames from the first key frame on (%u, want %u)", what, c.video,
              GOP + 10);
    }
    else {
        CHECK(0, "%s: clip #2 readable", what);
    }
    if (r.cb.path)
        unlink(r.cb.path);
    rig_close(&r);
}

/* The stream ends during a recording: clip finalized, callback, pipeline EOS. */
static void test_stream_ends_while_recording(NvDsSRContainerType container)
{
    const char *what = container == NVDSSR_CONTAINER_MKV ? "eos-rec/mkv" : "eos-rec/mp4";
    Rig r;
    NvDsSRSessionId sid = 0;
    Clip c;

    if (!rig_open(&r, container, g_dir, TRUE, FALSE, TRUE))
        return;
    feed_video(&r, 2 * GOP, FALSE);
    CHECK(NvDsSRStart(r.ctx, &sid, 1, 30, &r.cb) == NVDSSR_STATUS_OK, "%s: Start", what);
    feed_video(&r, 4 * GOP, FALSE);
    {
        GstFlowReturn ret;
        g_signal_emit_by_name(r.vsrc, "end-of-stream", &ret);
    }
    CHECK(wait_eos(&r, 5000), "%s: pipeline EOS", what);
    CHECK(wait_callback(&r, 1, 5000) == 1, "%s: callback", what);
    CHECK(clip_read(r.cb.path, &c) && c.video >= 2 * GOP && !c.first_video_delta,
          "%s: clip finalized with the frames up to EOS (%u)", what, c.video);
    if (r.cb.path)
        unlink(r.cb.path);
    rig_close(&r);
}

/* The stream ends while idle: the pipeline still reaches EOS, no clip. */
static void test_stream_ends_while_idle(NvDsSRContainerType container)
{
    const char *what = container == NVDSSR_CONTAINER_MKV ? "eos-idle/mkv" : "eos-idle/mp4";
    Rig r;

    if (!rig_open(&r, container, g_dir, TRUE, FALSE, TRUE))
        return;
    feed_video(&r, 2 * GOP, FALSE);
    {
        GstFlowReturn ret;
        g_signal_emit_by_name(r.vsrc, "end-of-stream", &ret);
    }
    CHECK(wait_eos(&r, 5000), "%s: pipeline EOS without a recording", what);
    CHECK(r.cb.calls == 0, "%s: no callback without a recording", what);
    rig_close(&r);
}

/* No dirpath: the clip goes to the current directory. Untimestamped frames still count. */
static void test_default_dir(NvDsSRContainerType container)
{
    const char *what = container == NVDSSR_CONTAINER_MKV ? "cwd/mkv" : "cwd/mp4";
    gchar *old = g_get_current_dir();
    gchar *expect;
    Rig r;
    NvDsSRSessionId sid = 0;
    Clip c;

    CHECK(chdir(g_dir) == 0, "chdir");
    if (!rig_open(&r, container, NULL, TRUE, FALSE, TRUE))
        goto out;
    feed_video(&r, GOP, FALSE);
    CHECK(NvDsSRStart(r.ctx, &sid, 1, 30, &r.cb) == NVDSSR_STATUS_OK, "%s: Start", what);
    feed_video(&r, 3 * GOP, TRUE);
    CHECK(NvDsSRStop(r.ctx, sid) == NVDSSR_STATUS_OK, "%s: Stop", what);
    CHECK(wait_callback(&r, 1, 5000) == 1, "%s: callback", what);
    expect = r.cb.filename ? g_build_filename(g_dir, r.cb.filename, NULL) : NULL;
    CHECK(r.cb.info.dirpath == NULL, "%s: info.dirpath NULL", what);
    CHECK(r.cb.filename && g_str_has_prefix(r.cb.filename, "life") &&
              g_str_has_suffix(r.cb.filename, ext(container)),
          "%s: <prefix>...%s", what, ext(container));
    CHECK(expect && clip_read(expect, &c) && c.video >= 3 * GOP && !c.first_video_delta,
          "%s: clip in the current directory with every frame (%u)", what, c.video);
    if (expect)
        unlink(expect);
    g_free(expect);
    rig_close(&r);
out:
    CHECK(chdir(old) == 0, "chdir back");
    g_free(old);
}

/* Start before the pipeline runs, Destroy before it ever plays: no callback later. */
static void test_destroy_pending(void)
{
    Rig r;
    NvDsSRSessionId sid = 0;

    if (!rig_open(&r, NVDSSR_CONTAINER_MP4, g_dir, TRUE, FALSE, FALSE))
        return;
    CHECK(NvDsSRStart(r.ctx, &sid, 1, 1, &r.cb) == NVDSSR_STATUS_OK,
          "pending: Start before PLAYING");
    CHECK(NvDsSRDestroy(r.ctx) == NVDSSR_STATUS_OK, "pending: Destroy");
    r.ctx = NULL;
    {
        gint64 end = g_get_monotonic_time() + 1300 * 1000;
        while (g_get_monotonic_time() < end)
            g_main_context_iteration(NULL, FALSE);
    }
    CHECK(r.cb.calls == 0, "pending: no callback after Destroy");
    gst_object_unref(r.pipe);
    r.pipe = NULL;
    rig_close(&r);
}

/* Destroy during an active recording on a playing pipeline finalizes the clip. */
static void test_destroy_while_recording(NvDsSRContainerType container)
{
    const char *what = container == NVDSSR_CONTAINER_MKV ? "destroy-rec/mkv" : "destroy-rec/mp4";
    Rig r;
    NvDsSRSessionId sid = 0;
    Clip c;
    gchar *path;

    if (!rig_open(&r, container, g_dir, TRUE, FALSE, TRUE))
        return;
    feed_video(&r, 2 * GOP, FALSE);
    CHECK(NvDsSRStart(r.ctx, &sid, 1, 30, &r.cb) == NVDSSR_STATUS_OK, "%s: Start", what);
    feed_video(&r, 4 * GOP, FALSE);
    CHECK(NvDsSRDestroy(r.ctx) == NVDSSR_STATUS_OK, "%s: Destroy while recording", what);
    r.ctx = NULL;
    g_mutex_lock(&r.cb.lock);
    CHECK(r.cb.calls == 1, "%s: callback delivered by the time Destroy returns", what);
    path = g_strdup(r.cb.path);
    g_mutex_unlock(&r.cb.lock);
    CHECK(clip_read(path, &c) && c.video >= 2 * GOP, "%s: finalized clip (%u frames)", what,
          c.video);
    if (path)
        unlink(path);
    g_free(path);
    rig_close(&r);
}

/* Audio-only record bin: cacheSize applies to audio too. */
static void test_audio_only(NvDsSRContainerType container)
{
    const char *what = container == NVDSSR_CONTAINER_MKV ? "audio-only/mkv" : "audio-only/mp4";
    Rig r;
    NvDsSRSessionId sid = 0;
    Clip c;

    if (!rig_open(&r, container, g_dir, FALSE, TRUE, TRUE))
        return;
    feed_audio(&r, 100, FALSE); /* 2 s of 20 ms packets */
    CHECK(NvDsSRStart(r.ctx, &sid, 1, 30, &r.cb) == NVDSSR_STATUS_OK, "%s: Start", what);
    feed_audio(&r, 101, TRUE);
    feed_audio(&r, 150, FALSE);
    CHECK(NvDsSRStop(r.ctx, sid) == NVDSSR_STATUS_OK, "%s: Stop", what);
    CHECK(wait_callback(&r, 1, 5000) == 1, "%s: callback", what);
    CHECK(r.cb.info.containsAudio && !r.cb.info.containsVideo, "%s: audio, no video", what);
    /* 1 s of history + 1 s live = ~100 packets. */
    CHECK(clip_read(r.cb.path, &c) && c.video == 0 && c.audio >= 90 && c.audio <= 102,
          "%s: clip holds startTime of audio history plus the live part (%u packets)", what,
          c.audio);
    if (r.cb.path)
        unlink(r.cb.path);
    rig_close(&r);
}

/*
 * GStreamer pads may be unlinked and linked again: the record bin's video
 * sink pad accepts a new link to the same or another upstream pad, and the
 * next clip records through it.
 */
static void test_relink_video_pad(NvDsSRContainerType container)
{
    const char *what = container == NVDSSR_CONTAINER_MKV ? "relink/mkv" : "relink/mp4";
    Rig r;
    NvDsSRSessionId sid = 0;
    Clip c;
    GstPad *src, *sink;

    if (!rig_open(&r, container, g_dir, TRUE, FALSE, FALSE))
        return;
    src = gst_element_get_static_pad(r.vsrc, "src");
    sink = gst_element_get_static_pad(r.ctx->recordbin, "sink");
    CHECK(gst_pad_unlink(src, sink), "%s: unlink video", what);
    CHECK(gst_pad_link(src, sink) == GST_PAD_LINK_OK, "%s: link video again", what);
    gst_object_unref(src);
    gst_object_unref(sink);
    CHECK(gst_element_set_state(r.pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "%s: PLAYING", what);
    CHECK(NvDsSRStart(r.ctx, &sid, 0, 30, &r.cb) == NVDSSR_STATUS_OK, "%s: Start", what);
    feed_video(&r, 2 * GOP, FALSE);
    CHECK(NvDsSRStop(r.ctx, sid) == NVDSSR_STATUS_OK, "%s: Stop", what);
    CHECK(wait_callback(&r, 1, 5000) == 1, "%s: callback", what);
    CHECK(clip_read(r.cb.path, &c) && c.video == 2 * GOP,
          "%s: clip recorded through the relinked pad (%u frames)", what, c.video);
    if (r.cb.path)
        unlink(r.cb.path);
    rig_close(&r);
}

/* Without its GStreamer elements the record bin can't be built. */
static void test_missing_elements(void)
{
    static const char *const missing[] = {"filesink", "tee", "queue"};
    for (guint i = 0; i < G_N_ELEMENTS(missing); i++) {
        NvDsSRInitParams params = {0};
        NvDsSRContext *ctx = NULL;
        hide_factory(missing[i]);
        CHECK(NvDsSRCreate(&ctx, &params) == NVDSSR_STATUS_ERROR,
              "Create without %s is NVDSSR_STATUS_ERROR", missing[i]);
        CHECK(ctx == NULL, "no context without %s", missing[i]);
    }
}

int main(int argc, char **argv)
{
    gboolean no_plugin_muxers, audio;
    gchar *vdesc;

    gst_init(&argc, &argv);
    no_plugin_muxers = argc > 1 && strcmp(argv[1], "--no-plugin-muxers") == 0;
    if (!have_factory("x264enc") || !have_factory("h264parse") || !have_factory("videotestsrc") ||
        !have_factory("appsrc") || !have_factory("qtdemux") || !have_factory("matroskademux") ||
        (!no_plugin_muxers && (!have_factory("qtmux") || !have_factory("matroskamux")))) {
        printf("SKIP missing x264enc/h264parse/videotestsrc/appsrc/muxers/demuxers\n");
        return 0;
    }
    vdesc = g_strdup_printf("videotestsrc num-buffers=120 pattern=ball ! "
                            "video/x-raw,format=I420,width=160,height=120,framerate=%d/1 ! "
                            "x264enc speed-preset=ultrafast tune=zerolatency bframes=0 "
                            "key-int-max=%d option-string=scenecut=0 ! h264parse ! "
                            "video/x-h264,stream-format=avc,alignment=au ! fakesink name=out",
                            FPS, GOP);
    if (!encode(vdesc, &g_video)) {
        g_free(vdesc);
        fprintf(stderr, "FAIL could not encode H.264 source\n");
        return 1;
    }
    g_free(vdesc);
    audio = have_factory("opusenc") && have_factory("opusparse") &&
            encode("audiotestsrc num-buffers=200 samplesperbuffer=960 ! "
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
    g_dir = g_dir_make_tmp("nvdssr-life-XXXXXX", NULL);
    if (!g_dir) {
        fprintf(stderr, "FAIL tmpdir\n");
        return 1;
    }
    test_stop_before_frames(NVDSSR_CONTAINER_MP4);
    test_stop_before_frames(NVDSSR_CONTAINER_MKV);
    test_stream_ends_while_recording(NVDSSR_CONTAINER_MP4);
    test_stream_ends_while_recording(NVDSSR_CONTAINER_MKV);
    test_stream_ends_while_idle(NVDSSR_CONTAINER_MP4);
    test_stream_ends_while_idle(NVDSSR_CONTAINER_MKV);
    test_default_dir(NVDSSR_CONTAINER_MP4);
    test_default_dir(NVDSSR_CONTAINER_MKV);
    test_destroy_pending();
    test_destroy_while_recording(NVDSSR_CONTAINER_MP4);
    test_destroy_while_recording(NVDSSR_CONTAINER_MKV);
    if (audio) {
        test_audio_only(NVDSSR_CONTAINER_MKV);
        test_audio_only(NVDSSR_CONTAINER_MP4);
    }
    else
        printf("note: audio-only recording not checked (opusenc/opusparse missing)\n");
    test_relink_video_pad(NVDSSR_CONTAINER_MP4);
    test_relink_video_pad(NVDSSR_CONTAINER_MKV);
    test_missing_elements();
    rmdir(g_dir);
    g_free(g_dir);
    stream_clear(&g_video);
    stream_clear(&g_audio);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdssr life cycle contract ok\n");
    return 0;
}
