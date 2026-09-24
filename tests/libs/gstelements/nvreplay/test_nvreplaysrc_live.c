/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live file:// loop for nvreplaysrc (issue #260; the #260 loop source was
 * renamed from nvreplay in #342), written from the packet
 * contract BEFORE implementation:
 *
 *   SKIP without nvreplaysrc, without a decoder, or without a generated clip.
 *   Else: nvreplaysrc uri=file://... file-loop=true ! fakesink PLAYING until
 *   ≥2 loops (buffer count ≥ 2× one-shot) or seek-on-EOS (seek / extra
 *   SEGMENT after the one-shot length), without crash.
 *   file-loop=false must EOS after one playthrough.
 *
 * CPU CI has no VA / no media file — this binary must SKIP (^SKIP), not FAIL.
 * Property/caps tests stay in test_nvreplaysrc.c.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

#define FRAME_W 256
#define FRAME_H 256
#define NUM_BUFFERS 8

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    GMainLoop *loop;
    guint buffers;
    guint segments;
    guint seeks;
    guint want;
    gboolean looping;
    gboolean got_eos;
    gboolean got_error;
} Run;

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static gboolean have_decoder(void)
{
    return have_factory("nvv4l2decoder") || have_factory("avdec_h264") ||
           have_factory("vah264dec") || have_factory("decodebin");
}

static gboolean on_timeout(gpointer user)
{
    g_main_loop_quit(user);
    return G_SOURCE_REMOVE;
}

static gboolean on_bus(GstBus *bus, GstMessage *msg, gpointer user)
{
    Run *r = user;

    (void)bus;
    switch (GST_MESSAGE_TYPE(msg)) {
        case GST_MESSAGE_EOS:
            r->got_eos = TRUE;
            if (!r->looping)
                g_main_loop_quit(r->loop);
            break;
        case GST_MESSAGE_ERROR: {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "bus error: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            r->got_error = TRUE;
            g_main_loop_quit(r->loop);
            break;
        }
        default:
            break;
    }
    return TRUE;
}

static GstPadProbeReturn on_sink_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Run *r = user;

    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        r->buffers++;
        if (r->looping && r->want && r->buffers >= r->want)
            g_main_loop_quit(r->loop);
    }
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(ev) == GST_EVENT_SEGMENT)
            r->segments++;
    }
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_UPSTREAM) {
        GstEvent *ev = GST_PAD_PROBE_INFO_EVENT(info);
        if (GST_EVENT_TYPE(ev) == GST_EVENT_SEEK)
            r->seeks++;
    }
    return GST_PAD_PROBE_OK;
}

static gboolean run_pipeline_eos(const char *desc, const char *what)
{
    GError *err = NULL;
    GstElement *pipe;
    GstBus *bus;
    GstMessage *msg;
    gboolean ok = FALSE;

    pipe = gst_parse_launch(desc, &err);
    if (!pipe) {
        fprintf(stderr, "%s parse: %s\n", what, err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    bus = gst_element_get_bus(pipe);
    if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        fprintf(stderr, "%s PLAYING failed\n", what);
        gst_object_unref(bus);
        gst_object_unref(pipe);
        return FALSE;
    }
    msg = gst_bus_timed_pop_filtered(bus, 25 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS)
        ok = TRUE;
    else if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "%s: %s (%s)\n", what, e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
    }
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    return ok;
}

static gboolean generate_clip(const char *path)
{
    const char *enc = NULL;
    const char *parse = have_factory("h264parse") ? "h264parse ! " : "";
    const char *mux = NULL;
    const char *fmt = "I420";
    gchar *desc;
    gboolean ok;

    if (!have_factory("videotestsrc"))
        return FALSE;
    if (have_factory("x264enc"))
        enc = "x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=8";
    else if (have_factory("vah264enc")) {
        enc = "vah264enc";
        fmt = "NV12";
    }
    else if (have_factory("nvv4l2h264enc")) {
        enc = "nvv4l2h264enc";
        fmt = "NV12";
    }
    else
        return FALSE;

    if (have_factory("qtmux"))
        mux = "qtmux";
    else if (have_factory("mp4mux"))
        mux = "mp4mux";
    else if (have_factory("mpegtsmux"))
        mux = "mpegtsmux";

    if (mux) {
        desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                               "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1 ! "
                               "%s ! %s%s ! filesink location=%s",
                               NUM_BUFFERS, fmt, FRAME_W, FRAME_H, enc, parse, mux, path);
    }
    else {
        desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                               "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1 ! "
                               "%s ! video/x-h264,stream-format=byte-stream,alignment=au ! "
                               "%sfilesink location=%s",
                               NUM_BUFFERS, fmt, FRAME_W, FRAME_H, enc, parse, path);
    }
    ok = run_pipeline_eos(desc, "clip generate");
    g_free(desc);
    return ok && access(path, R_OK) == 0;
}

static gboolean run_nvreplay(const char *uri, gboolean file_loop, guint want, Run *out)
{
    GError *err = NULL;
    GstElement *pipe, *sink;
    GstPad *sinkpad;
    GstBus *bus;
    gchar *desc;
    guint timeout_id;

    memset(out, 0, sizeof(*out));
    desc = g_strdup_printf("nvreplaysrc name=src uri=%s file-loop=%s ! "
                           "fakesink name=sink sync=false",
                           uri, file_loop ? "true" : "false");
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    if (!pipe) {
        fprintf(stderr, "parse nvreplay: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }

    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    CHECK(sink != NULL, "fakesink in pipeline");
    sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    CHECK(sinkpad != NULL, "fakesink sink pad");
    if (sinkpad) {
        gst_pad_add_probe(sinkpad,
                          GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM |
                              GST_PAD_PROBE_TYPE_EVENT_UPSTREAM,
                          on_sink_probe, out, NULL);
    }

    out->looping = file_loop;
    out->want = want;
    out->loop = g_main_loop_new(NULL, FALSE);
    bus = gst_element_get_bus(pipe);
    gst_bus_add_watch(bus, on_bus, out);
    timeout_id = g_timeout_add(20 * 1000, on_timeout, out->loop);

    if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        fprintf(stderr, "nvreplaysrc PLAYING failed (file-loop=%d)\n", file_loop);
        g_source_remove(timeout_id);
        gst_bus_remove_watch(bus);
        gst_object_unref(bus);
        if (sinkpad)
            gst_object_unref(sinkpad);
        if (sink)
            gst_object_unref(sink);
        gst_object_unref(pipe);
        g_main_loop_unref(out->loop);
        out->loop = NULL;
        return FALSE;
    }

    g_main_loop_run(out->loop);
    g_source_remove(timeout_id);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_bus_remove_watch(bus);
    gst_object_unref(bus);
    if (sinkpad)
        gst_object_unref(sinkpad);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
    g_main_loop_unref(out->loop);
    out->loop = NULL;
    return !out->got_error;
}

static void test_oneshot_eos(const char *uri, guint *oneshot)
{
    Run r;

    CHECK(run_nvreplay(uri, FALSE, 0, &r), "file-loop=false ran");
    CHECK(r.got_eos, "file-loop=false reaches EOS");
    CHECK(r.buffers >= 1, "file-loop=false ≥1 video buffer");
    printf("oneshot buffers=%u segments=%u eos=%d\n", r.buffers, r.segments, r.got_eos);
    *oneshot = r.buffers;
}

static void test_file_loop(const char *uri, guint oneshot)
{
    Run r;
    guint want;
    gboolean two_loops, seek_or_wrap;

    want = oneshot >= 1 ? oneshot * 2 : (guint)(NUM_BUFFERS * 2);
    CHECK(run_nvreplay(uri, TRUE, want, &r), "file-loop=true ran");
    printf("loop buffers=%u want=%u segments=%u seeks=%u eos=%d\n", r.buffers, want, r.segments,
           r.seeks, r.got_eos);
    two_loops = r.buffers >= want;
    seek_or_wrap = (oneshot >= 1 && r.buffers > oneshot) && (r.seeks >= 1 || r.segments >= 2);
    CHECK(two_loops || seek_or_wrap, "≥2 loops or seek-on-EOS");
    CHECK(!r.got_error, "file-loop=true no crash / error");
}

int main(int argc, char **argv)
{
    gchar *tmpdir = NULL;
    gchar *clip = NULL;
    gchar *uri = NULL;
    GError *err = NULL;
    guint oneshot = 0;
    int rc = 0;

    gst_init(&argc, &argv);

    if (!have_factory("nvreplaysrc")) {
        printf("SKIP nvreplaysrc factory missing (GST_PLUGIN_PATH?)\n");
        return 0;
    }
    if (!have_decoder()) {
        printf("SKIP without decoder\n");
        return 0;
    }

    tmpdir = g_dir_make_tmp("nvreplaysrcXXXXXX", &err);
    if (!tmpdir) {
        printf("SKIP cannot create temp dir: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 0;
    }
    clip = g_build_filename(tmpdir,
                            have_factory("qtmux") || have_factory("mp4mux") ? "clip.mp4"
                            : have_factory("mpegtsmux")                     ? "clip.ts"
                                                                            : "clip.h264",
                            NULL);
    if (!generate_clip(clip)) {
        printf("SKIP cannot produce a clip (no x264enc/vah264enc/nvv4l2h264enc or mux)\n");
        g_free(clip);
        rmdir(tmpdir);
        g_free(tmpdir);
        return 0;
    }
    uri = gst_filename_to_uri(clip, NULL);
    if (!uri) {
        printf("SKIP cannot build file:// URI\n");
        unlink(clip);
        g_free(clip);
        rmdir(tmpdir);
        g_free(tmpdir);
        return 0;
    }
    printf("clip uri=%s\n", uri);
    test_oneshot_eos(uri, &oneshot);
    test_file_loop(uri, oneshot);

    unlink(clip);
    rmdir(tmpdir);
    g_free(clip);
    g_free(tmpdir);
    g_free(uri);

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        rc = 1;
    }
    return rc;
}
