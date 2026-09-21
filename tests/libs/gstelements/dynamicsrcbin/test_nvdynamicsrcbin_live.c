/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live add/remove for nvdynamicsrcbin (issue #258), written from the
 * packet contract BEFORE implementation:
 *
 *   SKIP without videotestsrc (or a generated H.264 clip for file://).
 *   Else: start empty, add a videotestsrc (or file://) child at runtime,
 *   PLAYING, ≥1 buffer on src, add a second source, remove without crash.
 *
 * CPU CI has no media file — this binary must SKIP (^SKIP), not FAIL.
 * Property/signal tests stay in test_nvdynamicsrcbin.c.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

#define FRAME_W 256
#define FRAME_H 256
#define NUM_BUFFERS 12

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    guint buffers;
    guint stream_start;
    guint custom_eos;
} ProbeStats;

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static GstPadProbeReturn count_buffers(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    ProbeStats *st = user;
    GstEvent *ev;
    const GstStructure *s;

    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        st->buffers++;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM) {
        ev = GST_PAD_PROBE_INFO_EVENT(info);
        if (ev && GST_EVENT_TYPE(ev) == GST_EVENT_CUSTOM_DOWNSTREAM) {
            s = gst_event_get_structure(ev);
            if (s && gst_structure_has_name(s, "custom-stream-start-event"))
                st->stream_start++;
            if (s && gst_structure_has_name(s, "custom-eos-event"))
                st->custom_eos++;
        }
    }
    return GST_PAD_PROBE_OK;
}

static gboolean drain_error(GstElement *pipe, const char *what)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
    gboolean bad = FALSE;

    if (msg) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL %s: %s (%s)\n", what, e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        gst_message_unref(msg);
        bad = TRUE;
        g_fail++;
    }
    gst_object_unref(bus);
    return bad;
}

static gboolean wait_buffers(GstElement *pipe, ProbeStats *st, guint want, GstClockTime timeout)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstClockTime end = gst_util_get_timestamp() + timeout;

    while (st->buffers < want) {
        GstClockTime now = gst_util_get_timestamp();
        GstClockTime left;
        GstMessage *msg;

        if (now >= end)
            break;
        left = end - now;
        if (left > 50 * GST_MSECOND)
            left = 50 * GST_MSECOND;
        msg = gst_bus_timed_pop_filtered(bus, left, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
        if (msg) {
            if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
                GError *e = NULL;
                gchar *dbg = NULL;
                gst_message_parse_error(msg, &e, &dbg);
                fprintf(stderr, "wait_buffers: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
                g_clear_error(&e);
                g_free(dbg);
                gst_message_unref(msg);
                gst_object_unref(bus);
                return FALSE;
            }
            gst_message_unref(msg);
        }
    }
    gst_object_unref(bus);
    return st->buffers >= want;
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
        enc = "x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=15";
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

static GstElement *make_pipe(GstElement **src_out, GstElement **sink_out, ProbeStats *st)
{
    GstElement *pipe, *src, *sink;
    GstPad *sinkpad;

    pipe = gst_pipeline_new("nvdynamicsrcbin-live");
    src = gst_element_factory_make("nvdynamicsrcbin", "src");
    sink = gst_element_factory_make("fakesink", "sink");
    if (!pipe || !src || !sink) {
        CHECK(0, "pipeline elements");
        if (src)
            gst_object_unref(src);
        if (sink)
            gst_object_unref(sink);
        if (pipe)
            gst_object_unref(pipe);
        return NULL;
    }
    g_object_set(sink, "sync", FALSE, "qos", FALSE, "async", FALSE, NULL);
    gst_bin_add_many(GST_BIN(pipe), src, sink, NULL);
    if (!gst_element_link(src, sink)) {
        CHECK(0, "link nvdynamicsrcbin ! fakesink");
        gst_object_unref(pipe);
        return NULL;
    }
    sinkpad = gst_element_get_static_pad(sink, "sink");
    CHECK(sinkpad != NULL, "fakesink sink pad");
    if (sinkpad) {
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM,
                          count_buffers, st, NULL);
        gst_object_unref(sinkpad);
    }
    *src_out = src;
    *sink_out = sink;
    return pipe;
}

static void test_videotestsrc_add_remove(void)
{
    GstElement *pipe, *src, *sink;
    ProbeStats st = {0, 0, 0};
    gint id = -2;
    gchar *file = NULL;
    GstStateChangeReturn sr;

    if (!have_factory("videotestsrc")) {
        printf("SKIP videotestsrc factory missing\n");
        return;
    }
    if (!have_factory("nvdynamicsrcbin")) {
        printf("SKIP nvdynamicsrcbin factory missing\n");
        return;
    }

    pipe = make_pipe(&src, &sink, &st);
    if (!pipe)
        return;
    (void)sink;

    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "empty PLAYING");
    if (sr == GST_STATE_CHANGE_FAILURE) {
        gst_object_unref(pipe);
        return;
    }

    g_signal_emit_by_name(src, "add-source", "videotestsrc", 0);
    g_object_get(src, "current-id", &id, "current-file", &file, NULL);
    CHECK(id == 0, "current-id 0 after first add");
    CHECK(file && strcmp(file, "videotestsrc") == 0, "current-file videotestsrc");
    g_free(file);

    CHECK(wait_buffers(pipe, &st, 1, 8 * GST_SECOND), "≥1 buffer from videotestsrc child");
    CHECK(st.buffers >= 1, "buffer count ≥1");
    CHECK(st.stream_start >= 1, "custom-stream-start-event for source 0");

    g_signal_emit_by_name(src, "add-source", "videotestsrc", 1);
    g_object_get(src, "current-id", &id, NULL);
    CHECK(id == 0, "second add is queued; current-id stays 0");

    g_signal_emit_by_name(src, "remove-source", 0);
    CHECK(!drain_error(pipe, "remove source 0"), "remove source 0 no ERROR");

    CHECK(wait_buffers(pipe, &st, st.buffers + 1, 8 * GST_SECOND),
          "≥1 further buffer after remove/switch");

    g_object_get(src, "current-id", &id, NULL);
    CHECK(id == 1, "current-id 1 after removing head");

    g_signal_emit_by_name(src, "remove-source", 1);
    CHECK(!drain_error(pipe, "remove source 1"), "remove source 1 no ERROR");

    g_signal_emit_by_name(src, "terminate");
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
}

static void test_file_uri_add_remove(void)
{
    GstElement *pipe, *src, *sink;
    ProbeStats st = {0, 0, 0};
    gchar *uri;
    char path[] = "/tmp/nvdynamicsrcbin-live-XXXXXX.mp4";
    int fd;
    GstStateChangeReturn sr;
    gint id = -2;

    if (!have_factory("nvdynamicsrcbin")) {
        printf("SKIP nvdynamicsrcbin factory missing\n");
        return;
    }
    fd = mkstemps(path, 4);
    if (fd < 0) {
        printf("SKIP cannot create temp clip path\n");
        return;
    }
    close(fd);
    unlink(path);
    if (!generate_clip(path)) {
        printf("SKIP cannot generate H.264 clip for file://\n");
        return;
    }
    uri = g_strdup_printf("file://%s", path);

    pipe = make_pipe(&src, &sink, &st);
    if (!pipe) {
        g_free(uri);
        unlink(path);
        return;
    }
    (void)sink;

    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "file:// empty PLAYING");
    if (sr == GST_STATE_CHANGE_FAILURE) {
        g_free(uri);
        unlink(path);
        gst_object_unref(pipe);
        return;
    }

    g_signal_emit_by_name(src, "add-source", uri, 4);
    g_object_get(src, "current-id", &id, NULL);
    CHECK(id == 4, "file:// add-source current-id 4");

    if (!wait_buffers(pipe, &st, 1, 20 * GST_SECOND)) {
        fprintf(stderr, "FAIL file:// produced no buffers\n");
        g_fail++;
    }
    else {
        CHECK(st.buffers >= 1, "file:// ≥1 buffer");
    }

    g_signal_emit_by_name(src, "remove-source", 4);
    CHECK(!drain_error(pipe, "remove file://"), "remove file:// no ERROR");
    g_signal_emit_by_name(src, "terminate");
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    g_free(uri);
    unlink(path);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!have_factory("nvdynamicsrcbin")) {
        printf("SKIP nvdynamicsrcbin factory missing\n");
        return 0;
    }
    test_videotestsrc_add_remove();
    test_file_uri_add_remove();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdynamicsrcbin live ok\n");
    return 0;
}
