/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdsframeselector (issue #262).
 *
 * Derived from PARITY §4 ("identity + interval"), CLOSED-SET factory name
 * nvdsframeselector, and the packet In: keep every Nth buffer. interval=1 is
 * identity; interval=N forwards buffers whose 0-based index is a multiple of
 * N (first buffer always kept). Written before the CPU implementation.
 */
#include <stdio.h>
#include <string.h>

#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>

#include "gstnvdsframeselector.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define FRAME_DUR (GST_SECOND / 30)

static GstElement *make_sel(void)
{
    GstElement *e = gst_element_factory_make("nvdsframeselector", NULL);
    CHECK(e != NULL, "factory nvdsframeselector");
    return e;
}

static void test_factory_and_pads(void)
{
    GstElement *e = make_sel();
    GstPad *sink, *src;
    GstElementFactory *f;
    if (!e)
        return;
    f = gst_element_get_factory(e);
    CHECK(f != NULL, "factory handle");
    if (f)
        CHECK(gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
              "nvdsframeselector rank PRIMARY");
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    CHECK(sink != NULL, "sink pad");
    CHECK(src != NULL, "src pad");
    if (sink)
        gst_object_unref(sink);
    if (src)
        gst_object_unref(src);
    gst_object_unref(e);
}

static void test_interval_property(void)
{
    GstElement *e = make_sel();
    guint interval = 99;
    GParamSpec *ps;
    if (!e)
        return;
    ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "interval");
    CHECK(ps != NULL, "interval property");
    g_object_get(e, "interval", &interval, NULL);
    CHECK(interval == 1, "interval default 1 (identity / keep every buffer)");
    g_object_set(e, "interval", 3u, NULL);
    g_object_get(e, "interval", &interval, NULL);
    CHECK(interval == 3, "interval set 3");
    gst_object_unref(e);
}

static GstBuffer *make_rgba_buf(guint w, guint h, GstClockTime pts)
{
    GstBuffer *buf = gst_buffer_new_allocate(NULL, (gsize)w * h * 4, NULL);
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = FRAME_DUR;
    return buf;
}

static GstFlowReturn push_n(GstElement *src, guint n)
{
    guint i;
    for (i = 0; i < n; i++) {
        GstFlowReturn fr =
            gst_app_src_push_buffer(GST_APP_SRC(src), make_rgba_buf(32, 32, i * FRAME_DUR));
        if (fr != GST_FLOW_OK)
            return fr;
    }
    return gst_app_src_end_of_stream(GST_APP_SRC(src));
}

static void drain_pts(GstElement *sink, GstClockTime *pts, int max, int *n_out)
{
    int n = 0;
    for (;;) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 2 * GST_SECOND);
        GstBuffer *buf;
        if (!sample)
            break;
        buf = gst_sample_get_buffer(sample);
        if (n < max && pts && buf)
            pts[n] = GST_BUFFER_PTS(buf);
        n++;
        gst_sample_unref(sample);
    }
    *n_out = n;
}

static void run_interval(guint interval, guint n_in, int expect_n, const GstClockTime *expect_pts)
{
    GError *err = NULL;
    GstElement *pipe, *src, *sink;
    GstStateChangeReturn sr;
    GstClockTime pts[16];
    int n_out = 0;
    int i;
    gchar *desc =
        g_strdup_printf("appsrc name=s format=time is-live=false block=true "
                        "caps=video/x-raw,format=RGBA,width=32,height=32,framerate=30/1 ! "
                        "nvdsframeselector interval=%u ! appsink name=out sync=false drop=false",
                        interval);

    memset(pts, 0, sizeof(pts));
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse frameselector pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "s");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "out");
    CHECK(src && sink, "pipeline elements");
    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    CHECK(push_n(src, n_in) == GST_FLOW_OK, "push + EOS");
    drain_pts(sink, pts, (int)G_N_ELEMENTS(pts), &n_out);
    CHECK(n_out == expect_n, "kept buffer count");
    if (n_out != expect_n)
        fprintf(stderr, "  interval=%u in=%u got=%d expect=%d\n", interval, n_in, n_out, expect_n);
    if (expect_pts) {
        for (i = 0; i < expect_n && i < n_out; i++)
            CHECK(pts[i] == expect_pts[i], "kept buffer PTS is every Nth");
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    if (src)
        gst_object_unref(src);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
}

static void test_interval_identity(void)
{
    GstClockTime expect[6];
    guint i;
    for (i = 0; i < 6; i++)
        expect[i] = i * FRAME_DUR;
    run_interval(1, 6, 6, expect);
}

static void test_interval_every_2nd(void)
{
    /* keep every 2nd: indices 0,2,4 */
    GstClockTime expect[3] = {0, 2 * FRAME_DUR, 4 * FRAME_DUR};
    run_interval(2, 6, 3, expect);
}

static void test_interval_every_3rd(void)
{
    /* keep every 3rd: indices 0,3 */
    GstClockTime expect[2] = {0, 3 * FRAME_DUR};
    run_interval(3, 6, 2, expect);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdsframeselector_register(NULL), "register nvdsframeselector");
    test_factory_and_pads();
    test_interval_property();
    test_interval_identity();
    test_interval_every_2nd();
    test_interval_every_3rd();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsframeselector: all checks passed\n");
    return 0;
}
