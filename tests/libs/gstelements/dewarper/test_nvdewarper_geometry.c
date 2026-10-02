/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * #353: perspective keeps a landmark; fisheye, pushbroom, vertical cylinder,
 * equirectangular, and horizontal cylindrical move it. Invalid projection
 * ids and malformed configs fail the shipped element instead of emitting a
 * perspective image. Expected samples come from dewarper_oracle.h.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "dewarper_cfg.h"
#include "dewarper_oracle.h"
#include "gstnvdewarper.h"

#ifndef DEWARPER_FIXTURE_DIR
#define DEWARPER_FIXTURE_DIR "."
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    GAsyncQueue *q;
} RecvCtx;

static GstFlowReturn recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    RecvCtx *ctx = gst_pad_get_element_private(pad);
    (void)parent;
    g_async_queue_push(ctx->q, buf);
    return GST_FLOW_OK;
}

static gboolean recv_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    (void)pad;
    (void)parent;
    gst_event_unref(event);
    return TRUE;
}

static void paint_coords(guint8 *p, gint stride, gint w, gint h)
{
    gint x, y;
    for (y = 0; y < h; y++) {
        guint8 *row = p + y * stride;
        memset(row, 0, (size_t)stride);
        for (x = 0; x < w; x++) {
            guint8 *px = row + x * 4;
            px[0] = (guint8)x;
            px[1] = (guint8)y;
            px[2] = 17;
            px[3] = 255;
        }
    }
}

static GstBuffer *make_coords(void)
{
    GstVideoInfo info;
    GstMapInfo map;
    GstBuffer *buf;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, GEO_W, GEO_H);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf)
        return NULL;
    if (!gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        gst_buffer_unref(buf);
        return NULL;
    }
    paint_coords(map.data, (gint)info.stride[0], GEO_W, GEO_H);
    gst_buffer_unmap(buf, &map);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, GEO_W, GEO_H);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static int read_px(GstBuffer *buf, gint x, gint y, guint8 out[4])
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 *p;
    gint stride;
    memset(out, 0, 4);
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, GEO_W, GEO_H);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 0;
    p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
    stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
    if (!p || x < 0 || y < 0 || x >= GEO_W || y >= GEO_H) {
        gst_video_frame_unmap(&f);
        return 0;
    }
    memcpy(out, p + y * stride + x * 4, 4);
    gst_video_frame_unmap(&f);
    return 1;
}

static GstBuffer *run_path(const char *path, GstBuffer *in, GstFlowReturn *flow)
{
    GstElement *e;
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *out = NULL;
    GstSegment seg;
    *flow = GST_FLOW_ERROR;
    e = gst_element_factory_make("nvdewarper", NULL);
    CHECK(e != NULL, "factory nvdewarper");
    if (!e) {
        if (in)
            gst_buffer_unref(in);
        return NULL;
    }
    g_object_set(e, "config-file", path, "gpu-id", 0, NULL);
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = gst_pad_new("src", GST_PAD_SRC);
    recv = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(recv, &ctx);
    gst_pad_set_chain_function(recv, recv_chain);
    gst_pad_set_event_function(recv, recv_event);
    gst_pad_set_active(push, TRUE);
    gst_pad_set_active(recv, TRUE);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width", G_TYPE_INT,
                               GEO_W, "height", G_TYPE_INT, GEO_H, "framerate", GST_TYPE_FRACTION,
                               30, 1, NULL);
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(push, gst_event_new_stream_start("nvdewarper-geo"));
    gst_pad_push_event(push, gst_event_new_caps(gst_caps_ref(caps)));
    gst_pad_push_event(push, gst_event_new_segment(&seg));
    if (in)
        *flow = gst_pad_push(push, in);
    if (*flow == GST_FLOW_OK)
        out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    else
        out = g_async_queue_try_pop(ctx.q);
    gst_element_set_state(e, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_object_unref(e);
    return out;
}

static void test_geometry(void)
{
    int i;
    CHECK(DEWARP_GEO_NCASE >= 4, "at least 4 projections");
    for (i = 0; i < DEWARP_GEO_NCASE; i++) {
        const DewarpGeoCase *c = &DEWARP_GEO_CASES[i];
        char path[512];
        char err[160];
        guint8 px[4];
        GstFlowReturn flow = GST_FLOW_ERROR;
        GstBuffer *out;
        snprintf(path, sizeof path, "%s/%s", DEWARPER_FIXTURE_DIR, c->fixture);
        out = run_path(path, make_coords(), &flow);
        CHECK(flow == GST_FLOW_OK && out != NULL, c->name);
        if (!out)
            continue;
        err[0] = '\0';
        if (!read_px(out, c->x, c->y, px) || !geo_pixel_ok(c, px, err, sizeof err))
            CHECK(0, err[0] ? err : c->name);
        else
            geo_report(c, px[0], px[1]);
        gst_buffer_unref(out);
    }
}

static void test_reject(const char *body, const char *tag)
{
    gchar *dir = g_dir_make_tmp("nvdewarper-353-XXXXXX", NULL);
    gchar *path;
    DewarpConfig cfg;
    GstFlowReturn flow = GST_FLOW_OK;
    GstBuffer *out;
    CHECK(dir != NULL, "tmpdir");
    if (!dir)
        return;
    path = g_build_filename(dir, "bad.txt", NULL);
    CHECK(g_file_set_contents(path, body, -1, NULL), tag);
    gst_nv_dewarper_cfg_init(&cfg);
    cfg.output_width = 7;
    CHECK(!gst_nv_dewarper_cfg_parse(path, &cfg), tag);
    CHECK(cfg.output_width == 7 && cfg.n_surfaces == 0, "failed parse does not install perspective");
    out = run_path(path, make_coords(), &flow);
    CHECK(flow == GST_FLOW_ERROR, tag);
    CHECK(out == NULL, "invalid config must not emit an image");
    if (out)
        gst_buffer_unref(out);
    unlink(path);
    g_free(path);
    rmdir(dir);
    g_free(dir);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdewarper_register(NULL), "register");
    test_geometry();
    test_reject("[surface0]\nprojection-type=3\n", "missing [property]");
    test_reject("this is not a key file {{\n", "malformed config");
    test_reject("[property]\noutput-width=64\noutput-height=48\nnum-batch-buffers=1\n\n"
                "[surface0]\nprojection-type=99\nwidth=64\nheight=48\n",
                "projection-type 99");
    test_reject("[property]\noutput-width=64\noutput-height=48\nnum-batch-buffers=1\n\n"
                "[surface0]\nprojection-type=0\nwidth=64\nheight=48\n",
                "projection-type 0");
    test_reject("[property]\noutput-width=64\noutput-height=48\nnum-batch-buffers=1\n\n"
                "[surface0]\nprojection-type=nope\nwidth=64\nheight=48\n",
                "projection-type token");
    test_reject("[property]\noutput-width=64\noutput-height=48\nnum-batch-buffers=1\n\n"
                "[surface0]\nwidth=64\nheight=48\n",
                "missing projection-type");
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdewarper_geometry: all checks passed\n");
    return 0;
}
