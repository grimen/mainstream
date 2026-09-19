/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nveglglessink (packet test1-host, #75).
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
                 "window-width", 640, "window-height", 480, "display-id", 1, NULL);
    gboolean sync = TRUE, qos = FALSE, asyncv = TRUE;
    gint x = 0, y = 0, w = 0, h = 0, display = 0;
    g_object_get(e, "sync", &sync, "qos", &qos, "async", &asyncv, "window-x", &x, "window-y", &y,
                 "window-width", &w, "window-height", &h, "display-id", &display, NULL);
    CHECK(sync == FALSE, "sync set false");
    CHECK(qos == TRUE, "qos set true");
    CHECK(asyncv == FALSE, "async set false");
    CHECK(x == 10 && y == 20, "window origin set");
    CHECK(w == 640 && h == 480, "window size set");
    CHECK(display == 1, "display-id set 1");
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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_eglglessink_register(NULL), "register nveglglessink");
    test_factory_name();
    test_md_property_names_present();
    test_property_defaults();
    test_property_roundtrip();
    test_videotestsrc_eos();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nveglglessink: all checks passed\n");
    return 0;
}
