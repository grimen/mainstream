/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nveglglessink (packet test1-host).
 *
 * Derived from the public DeepStream sink table (NVIDIA skills
 * gstreamer_plugins.md "Sink Plugins / nveglglessink" Key Properties)
 * BEFORE implementation. Element name nveglglessink. Host backends:
 * waylandsink, then autovideosink/glimagesink, then fakesink so cpu-ci
 * negotiates. Unmapped NVIDIA window/display props: accepted, logged-once
 * no-op.
 */
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <gst/gst.h>
#include "gstnveglglessink.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstElement *make_sink(void)
{
    GstElement *e = gst_element_factory_make("nveglglessink", NULL);
    CHECK(e != NULL, "factory nveglglessink");
    return e;
}

/* Rows from the public DS nveglglessink Key Properties table. */
static const char *k_md_sink_props[] = {
    "sync", "window-x", "window-y", "window-width", "window-height", "display-id",
};

/* GstBaseSink names the same public NVIDIA skills doc sets on this element. */
static const char *k_basesink_props[] = {
    "qos",
    "async",
};

static void test_factory_name(void)
{
    GstElement *e = make_sink();
    if (e)
        gst_object_unref(e);
}

static void test_md_property_names_present(void)
{
    GstElement *e = make_sink();
    if (!e)
        return;
    GObjectClass *klass = G_OBJECT_GET_CLASS(e);
    for (size_t i = 0; i < G_N_ELEMENTS(k_md_sink_props); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, k_md_sink_props[i]);
        CHECK(ps != NULL, k_md_sink_props[i]);
    }
    for (size_t i = 0; i < G_N_ELEMENTS(k_basesink_props); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, k_basesink_props[i]);
        CHECK(ps != NULL, k_basesink_props[i]);
    }
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_sink();
    if (!e)
        return;
    gboolean sync = FALSE, qos = TRUE, asyncv = FALSE;
    gint x = -1, y = -1, w = -1, h = -1, display = -1;
    g_object_get(e, "sync", &sync, "qos", &qos, "async", &asyncv, "window-x", &x, "window-y", &y,
                 "window-width", &w, "window-height", &h, "display-id", &display, NULL);
    CHECK(sync == TRUE, "sync default TRUE");
    CHECK(qos == FALSE, "qos default FALSE (GstBaseSink)");
    CHECK(asyncv == TRUE, "async default TRUE");
    CHECK(x == 0 && y == 0, "window origin default 0");
    CHECK(w == 0 && h == 0, "window size default 0");
    CHECK(display == 0, "display-id default 0");
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_sink();
    if (!e)
        return;
    g_object_set(e, "sync", FALSE, "qos", TRUE, "async", FALSE, "window-x", 10, "window-y", 20,
                 "window-width", 640, "window-height", 480, "display-id", 1, "gpu-id", 2u, NULL);
    /* Setting a no-op property a second time keeps the new value without error. */
    g_object_set(e, "window-x", 12, "gpu-id", 3u, NULL);
    gboolean sync = TRUE, qos = FALSE, asyncv = TRUE;
    gint x = 0, y = 0, w = 0, h = 0, display = 0;
    guint gpu_id = 0;
    g_object_get(e, "sync", &sync, "qos", &qos, "async", &asyncv, "window-x", &x, "window-y", &y,
                 "window-width", &w, "window-height", &h, "display-id", &display, "gpu-id", &gpu_id,
                 NULL);
    CHECK(sync == FALSE, "sync set false");
    CHECK(qos == TRUE, "qos set true");
    CHECK(asyncv == FALSE, "async set false");
    CHECK(x == 12 && y == 20, "window origin set");
    CHECK(w == 640 && h == 480, "window size set");
    CHECK(display == 1, "display-id set 1");
    CHECK(gpu_id == 3u, "gpu-id set 3");
    gst_object_unref(e);
}

static void wait_eos(GstElement *pipe, const char *label, GstClockTime timeout)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "set PLAYING");
    GstMessage *msg = gst_bus_timed_pop_filtered(bus, timeout, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL, "bus message");
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL pipeline %s: %s (%s)\n", label, e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS");
    }
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
}

static void test_videotestsrc_eos(void)
{
    /*
     * cpu-ci has no compositor. Clear display env so the host fallback
     * takes the fakesink path and still reaches EOS.
     */
    g_unsetenv("DISPLAY");
    g_unsetenv("WAYLAND_DISPLAY");
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch("videotestsrc num-buffers=8 pattern=ball ! "
                                        "video/x-raw,format=NV12,width=320,height=240,framerate=30/"
                                        "1 ! nveglglessink sync=false",
                                        &err);
    CHECK(pipe != NULL, "parse videotestsrc ! nveglglessink");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    wait_eos(pipe, "videotestsrc nveglglessink", 15 * GST_SECOND);
    gst_object_unref(pipe);
}

static void test_live_property_forwarding(void)
{
    g_unsetenv("DISPLAY");
    g_unsetenv("WAYLAND_DISPLAY");
    GstElement *e = make_sink();
    if (!e)
        return;
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, "sink READY");
    g_object_set(e, "sync", FALSE, "qos", TRUE, "async", FALSE, NULL);
    GstElement *inner = gst_bin_get_by_name(GST_BIN(e), "vsink");
    CHECK(inner != NULL, "inner vsink exists in READY");
    if (inner) {
        gboolean s = TRUE, q = FALSE, a = TRUE;
        g_object_get(inner, "sync", &s, "qos", &q, "async", &a, NULL);
        CHECK(s == FALSE, "live sync forwarded to inner sink");
        CHECK(q == TRUE, "live qos forwarded to inner sink");
        CHECK(a == FALSE, "live async forwarded to inner sink");
        gst_object_unref(inner);
    }
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

static void check_fakesink_for_env(const char *display, const char *wl, const char *xdg,
                                   const char *label)
{
    if (display)
        g_setenv("DISPLAY", display, TRUE);
    else
        g_unsetenv("DISPLAY");
    if (wl)
        g_setenv("WAYLAND_DISPLAY", wl, TRUE);
    else
        g_unsetenv("WAYLAND_DISPLAY");
    if (xdg)
        g_setenv("XDG_RUNTIME_DIR", xdg, TRUE);
    else
        g_unsetenv("XDG_RUNTIME_DIR");

    GstElement *e = make_sink();
    if (!e)
        return;
    CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE, label);
    GstElement *inner = gst_bin_get_by_name(GST_BIN(e), "vsink");
    GstElementFactory *f = inner ? gst_element_get_factory(inner) : NULL;
    const gchar *fname = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : "";
    CHECK(g_strcmp0(fname, "fakesink") == 0, label);
    if (inner)
        gst_object_unref(inner);
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

static void test_display_env_probing(void)
{
    /* Unreachable or malformed display envs must safely fall back to fakesink. */
    check_fakesink_for_env(NULL, "wayland-0", NULL,
                           "relative WAYLAND_DISPLAY without XDG_RUNTIME_DIR");
    check_fakesink_for_env(NULL, "/tmp/mainstream-no-such-wl-sock", NULL,
                           "unreachable absolute WAYLAND_DISPLAY");
    check_fakesink_for_env("unix:29128", NULL, NULL, "unreachable unix:N DISPLAY");
    check_fakesink_for_env(":abc", NULL, NULL, "non-numeric DISPLAY");
    check_fakesink_for_env(":0bad", NULL, NULL, "trailing-junk DISPLAY");
}

/* In-process graphical sink fixture so backend selection is tested deterministically
 * without talking to a real Wayland/X11 compositor. */
static gboolean g_stub_fail_link;

typedef struct {
    GstElement parent;
    GstPad *sink;
} StubVideoSink;
typedef struct {
    GstElementClass parent_class;
} StubVideoSinkClass;
G_DEFINE_TYPE(StubVideoSink, stub_video_sink, GST_TYPE_ELEMENT);

static GstStaticPadTemplate stub_sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-raw, format=(string)NV12"));

static GstFlowReturn stub_sink_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    (void)pad;
    (void)parent;
    gst_buffer_unref(buf);
    return GST_FLOW_OK;
}

static gboolean stub_sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    if (GST_EVENT_TYPE(event) == GST_EVENT_EOS) {
        gst_element_post_message(GST_ELEMENT(parent), gst_message_new_eos(parent));
        gst_event_unref(event);
        return TRUE;
    }
    return gst_pad_event_default(pad, parent, event);
}

static void stub_video_sink_class_init(StubVideoSinkClass *klass)
{
    GstElementClass *e = GST_ELEMENT_CLASS(klass);
    gst_element_class_set_static_metadata(e, "Stub video sink", "Sink/Video",
                                          "Headless backend selection fixture", "mainstream tests");
    gst_element_class_add_static_pad_template(e, &stub_sink_tmpl);
}

static void stub_video_sink_init(StubVideoSink *self)
{
    GST_OBJECT_FLAG_SET(self, GST_ELEMENT_FLAG_SINK);
    if (g_stub_fail_link)
        return;
    self->sink = gst_pad_new_from_static_template(&stub_sink_tmpl, "sink");
    gst_pad_set_chain_function(self->sink, stub_sink_chain);
    gst_pad_set_event_function(self->sink, stub_sink_event);
    gst_element_add_pad(GST_ELEMENT(self), self->sink);
}

typedef struct {
    StubVideoSink parent;
} StubGlSink;
typedef struct {
    StubVideoSinkClass parent_class;
} StubGlSinkClass;
G_DEFINE_TYPE(StubGlSink, stub_gl_sink, stub_video_sink_get_type());

static void stub_gl_sink_class_init(StubGlSinkClass *klass)
{
    (void)klass;
}

static void stub_gl_sink_init(StubGlSink *self)
{
    (void)self;
}

static void remove_factory_if_present(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (f) {
        gst_registry_remove_feature(gst_registry_get(), GST_PLUGIN_FEATURE(f));
        gst_object_unref(f);
    }
}

static void test_graphical_backend_selection(void)
{
    gchar *tmpdir = g_dir_make_tmp("eglsink-wl-XXXXXX", NULL);
    if (!tmpdir)
        return;
    gchar *sock_path = g_build_filename(tmpdir, "wayland-0", NULL);
    int srv = socket(AF_UNIX, SOCK_STREAM, 0);
    struct sockaddr_un addr = {0};
    addr.sun_family = AF_UNIX;
    g_strlcpy(addr.sun_path, sock_path, sizeof(addr.sun_path));
    if (srv < 0 || bind(srv, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(srv, 4) != 0) {
        if (srv >= 0)
            close(srv);
        unlink(sock_path);
        rmdir(tmpdir);
        g_free(sock_path);
        g_free(tmpdir);
        return;
    }

    remove_factory_if_present("waylandsink");
    remove_factory_if_present("glimagesink");
    remove_factory_if_present("autovideosink");
    CHECK(gst_element_register(NULL, "waylandsink", GST_RANK_PRIMARY, stub_video_sink_get_type()),
          "register stub waylandsink");
    CHECK(gst_element_register(NULL, "glimagesink", GST_RANK_PRIMARY, stub_gl_sink_get_type()),
          "register stub glimagesink");

    /* Live Wayland socket selects waylandsink + videoconvert. */
    g_stub_fail_link = FALSE;
    g_unsetenv("DISPLAY");
    g_setenv("WAYLAND_DISPLAY", sock_path, TRUE);
    {
        GError *err = NULL;
        GstElement *pipe = gst_parse_launch(
            "videotestsrc num-buffers=2 ! video/x-raw,format=NV12,width=32,height=32 ! "
            "nveglglessink name=s sync=false",
            &err);
        CHECK(pipe != NULL && err == NULL, "wayland stub pipeline");
        if (pipe) {
            GstElement *s = gst_bin_get_by_name(GST_BIN(pipe), "s");
            CHECK(gst_element_set_state(pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
                  "wayland stub READY");
            GstElement *inner = s ? gst_bin_get_by_name(GST_BIN(s), "vsink") : NULL;
            GstElementFactory *f = inner ? gst_element_get_factory(inner) : NULL;
            CHECK(f && g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)),
                                 "waylandsink") == 0,
                  "selected waylandsink for live Wayland socket");
            if (inner)
                gst_object_unref(inner);
            if (s)
                gst_object_unref(s);
            wait_eos(pipe, "wayland stub eos", 10 * GST_SECOND);
            gst_object_unref(pipe);
        }
        g_clear_error(&err);
    }

    /* Remote DISPLAY without Wayland selects glimagesink + videoconvert. */
    g_unsetenv("WAYLAND_DISPLAY");
    g_setenv("DISPLAY", "remotehost:0", TRUE);
    {
        GstElement *e = make_sink();
        if (e) {
            CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
                  "remote DISPLAY glimagesink READY");
            GstElement *inner = gst_bin_get_by_name(GST_BIN(e), "vsink");
            GstElementFactory *f = inner ? gst_element_get_factory(inner) : NULL;
            CHECK(f && g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)),
                                 "glimagesink") == 0,
                  "selected glimagesink for remote DISPLAY");
            if (inner)
                gst_object_unref(inner);
            gst_element_set_state(e, GST_STATE_NULL);
            gst_object_unref(e);
        }
    }

    /* Failing graphical backends (missing sink pad) fall through cleanly to fakesink. */
    g_stub_fail_link = TRUE;
    g_setenv("WAYLAND_DISPLAY", sock_path, TRUE);
    g_setenv("DISPLAY", "remotehost:0", TRUE);
    {
        GstElement *e = make_sink();
        if (e) {
            CHECK(gst_element_set_state(e, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
                  "failing graphical sinks fall back to fakesink");
            GstElement *inner = gst_bin_get_by_name(GST_BIN(e), "vsink");
            GstElementFactory *f = inner ? gst_element_get_factory(inner) : NULL;
            CHECK(f && g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)), "fakesink") ==
                           0,
                  "fell through failed waylandsink and glimagesink to fakesink");
            if (inner)
                gst_object_unref(inner);
            gst_element_set_state(e, GST_STATE_NULL);
            gst_object_unref(e);
        }
    }
    g_stub_fail_link = FALSE;

    g_unsetenv("DISPLAY");
    g_unsetenv("WAYLAND_DISPLAY");
    close(srv);
    unlink(sock_path);
    rmdir(tmpdir);
    g_free(sock_path);
    g_free(tmpdir);
}

static gpointer push_one_buffer(gpointer pad)
{
    GstBuffer *buffer = gst_buffer_new_allocate(NULL, 16 * 16 * 4, NULL);
    gst_buffer_memset(buffer, 0, 0, 16 * 16 * 4);
    return GINT_TO_POINTER(gst_pad_chain(pad, buffer));
}

/* GstBaseSink contract: a sink on its way to PLAYING that waits for a first buffer
 * goes on to PLAYING when the buffer comes. That holds too when the sink joins a
 * pipeline that is already PLAYING and is set to PLAYING again, as happens when an
 * application adds a branch per stream. */
static void test_sink_added_to_playing_pipeline(void)
{
    GstElement *pipe = gst_pipeline_new("late");
    GstElement *sink = make_sink();
    GstPad *pad;
    GThread *push;
    GstSegment segment;
    GstCaps *caps;
    GstState state = GST_STATE_NULL;

    g_object_set(sink, "sync", FALSE, NULL);
    gst_bin_add(GST_BIN(pipe), gst_element_factory_make("identity", NULL));
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_SUCCESS,
          "pipeline is PLAYING");
    gst_bin_add(GST_BIN(pipe), sink);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_ASYNC,
          "new sink waits for a buffer");

    pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_send_event(pad, gst_event_new_stream_start("late"));
    caps = gst_caps_from_string("video/x-raw,format=RGBA,width=16,height=16,framerate=30/1");
    gst_pad_send_event(pad, gst_event_new_caps(caps));
    gst_caps_unref(caps);
    gst_segment_init(&segment, GST_FORMAT_TIME);
    gst_pad_send_event(pad, gst_event_new_segment(&segment));
    /* The sink blocks this push until it is PLAYING, so push from another thread. */
    push = g_thread_new("push", push_one_buffer, pad);
    for (int i = 0; i < 500 && state != GST_STATE_PLAYING; i++) {
        gst_element_get_state(sink, &state, NULL, 0);
        g_usleep(10 * 1000);
    }
    CHECK(state == GST_STATE_PLAYING, "sink reaches PLAYING after its first buffer");

    gst_element_set_state(pipe, GST_STATE_NULL);
    CHECK(GPOINTER_TO_INT(g_thread_join(push)) == GST_FLOW_OK, "first buffer is accepted");
    gst_object_unref(pad);
    gst_object_unref(pipe);
}

/* The same sink still stops at PAUSED when that is all the pipeline asks for. */
static void test_sink_stays_paused(void)
{
    GstElement *pipe = gst_parse_launch(
        "videotestsrc ! video/x-raw,format=RGBA,width=16,height=16 ! nveglglessink name=s", NULL);
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "s");
    GstState state = GST_STATE_NULL;
    gst_element_set_state(pipe, GST_STATE_PAUSED);
    CHECK(gst_element_get_state(pipe, &state, NULL, 5 * GST_SECOND) == GST_STATE_CHANGE_SUCCESS,
          "pipeline prerolls");
    CHECK(state == GST_STATE_PAUSED, "pipeline is PAUSED");
    g_usleep(100 * 1000);
    gst_element_get_state(sink, &state, NULL, 0);
    CHECK(state == GST_STATE_PAUSED, "sink is PAUSED");
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(sink);
    gst_object_unref(pipe);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_eglglessink_register(NULL), "register nveglglessink");
    test_factory_name();
    test_md_property_names_present();
    test_property_defaults();
    test_property_roundtrip();
    test_videotestsrc_eos();
    test_live_property_forwarding();
    test_display_env_probing();
    test_graphical_backend_selection();
    test_sink_added_to_playing_pipeline();
    test_sink_stays_paused();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nveglglessink: all checks passed\n");
    return 0;
}
