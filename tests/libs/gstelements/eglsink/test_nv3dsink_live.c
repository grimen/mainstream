/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live PLAYING for nv3dsink (issue #270), written from the packet
 * contract BEFORE implementation:
 *
 *   SKIP without a display (no WAYLAND_DISPLAY / DISPLAY) — cpu-ci has
 *   no compositor. CTest SKIP_REGULAR_EXPRESSION is ^SKIP.
 *   Else: videotestsrc ! nv3dsink PLAYING to EOS (sync=false).
 *
 * Factory / klass / caps stay in test_nv3dsink.c.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static gboolean have_display(void)
{
    const gchar *w = g_getenv("WAYLAND_DISPLAY");
    const gchar *d = g_getenv("DISPLAY");
    return (w && w[0]) || (d && d[0]);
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

int main(int argc, char **argv)
{
    GError *err = NULL;
    GstElement *pipe;

    gst_init(&argc, &argv);

    if (!have_display()) {
        printf("SKIP no display\n");
        return 0;
    }
    if (!have_factory("videotestsrc")) {
        printf("SKIP videotestsrc factory missing\n");
        return 0;
    }
    if (!have_factory("nv3dsink")) {
        printf("SKIP nv3dsink factory missing\n");
        return 0;
    }

    pipe = gst_parse_launch("videotestsrc num-buffers=8 pattern=ball ! "
                            "video/x-raw,format=NV12,width=320,height=240,framerate=30/"
                            "1 ! nv3dsink sync=false",
                            &err);
    CHECK(pipe != NULL, "parse videotestsrc ! nv3dsink");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 1;
    }
    wait_eos(pipe, "videotestsrc nv3dsink", 15 * GST_SECOND);
    gst_object_unref(pipe);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nv3dsink live ok\n");
    return 0;
}
