/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvof / nvofvisual (packet #188).
 *
 * Derived BEFORE implementation from:
 *   DS 9.1 Gst-nvof docs (gpu-id, dump-of-meta, preset-level, pool-size,
 *     grid-size; NV12 in; NvDsOpticalFlowMeta user meta; S10.5 /32)
 *   DS 9.1 Gst-nvofvisual docs (gpu-id; HSV color-wheel from MV data)
 *   includes/nvds_opticalflow_meta.h (NvOFFlowVector, NvDsOpticalFlowMeta)
 *   includes/nvdsmeta.h (NVDS_OPTICAL_FLOW_META)
 *   Packet gate: GstBaseTransform two-frame state; moving block on black
 *     → non-zero flow in that region on CPU; OpenCV not required.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsmeta.h"
#include "gstnvof.h"
#include "gstnvofvisual.h"
#include "nvbufsurface.h"
#include "nvds_opticalflow_meta.h"
#include "nvdsmeta.h"
#include "of_meta.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define FRAME_W 64
#define FRAME_H 48
#define BLOCK 16
#define SHIFT 8
#define BLOCK1_X 8
#define BLOCK1_Y 16
#define BLOCK2_X (BLOCK1_X + SHIFT)
#define BLOCK2_Y BLOCK1_Y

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

static GstPad *make_recv_pad(RecvCtx *ctx)
{
    GstPad *pad = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(pad, ctx);
    gst_pad_set_chain_function(pad, recv_chain);
    gst_pad_set_event_function(pad, recv_event);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static GstPad *make_push_pad(void)
{
    GstPad *pad = gst_pad_new("src", GST_PAD_SRC);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static GstCaps *rgba_caps(gint w, gint h)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width", G_TYPE_INT,
                               w, "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
}

static gboolean push_preamble(GstPad *src, GstCaps *caps, const char *sid)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(src, gst_event_new_stream_start(sid)))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static void paint_block(guint8 *p, gint stride, gint w, gint h, gint bx, gint by)
{
    gint x, y;
    (void)w;
    memset(p, 0, (size_t)stride * (size_t)h);
    for (y = by; y < by + BLOCK && y < h; y++) {
        for (x = bx; x < bx + BLOCK && x < w; x++) {
            guint8 *px = p + y * stride + x * 4;
            px[0] = 220;
            px[1] = 220;
            px[2] = 220;
            px[3] = 255;
        }
    }
}

static GstBuffer *make_rgba_block(gint w, gint h, gint bx, gint by, GstClockTime pts)
{
    GstVideoInfo info;
    GstMapInfo map;
    GstBuffer *buf;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf)
        return NULL;
    if (!gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        gst_buffer_unref(buf);
        return NULL;
    }
    paint_block(map.data, (gint)info.stride[0], w, h, bx, by);
    gst_buffer_unmap(buf, &map);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, w, h);
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static void paint_patch(guint8 *p, gint stride, gint w, gint h, gint bx, gint by, gint bw, gint bh)
{
    gint x, y;
    memset(p, 0, (size_t)stride * (size_t)h);
    for (y = by; y < by + bh && y < h; y++) {
        if (y < 0)
            continue;
        for (x = bx; x < bx + bw && x < w; x++) {
            guint8 *px;
            if (x < 0)
                continue;
            px = p + y * stride + x * 4;
            px[0] = 220;
            px[1] = 220;
            px[2] = 220;
            px[3] = 255;
        }
    }
}

static GstBuffer *make_rgba_patch(gint w, gint h, gint bx, gint by, gint bw, gint bh,
                                  GstClockTime pts)
{
    GstVideoInfo info;
    GstMapInfo map;
    GstBuffer *buf;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf)
        return NULL;
    if (!gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        gst_buffer_unref(buf);
        return NULL;
    }
    paint_patch(map.data, (gint)info.stride[0], w, h, bx, by, bw, bh);
    gst_buffer_unmap(buf, &map);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, w, h);
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static GstElement *make_of(void)
{
    GstElement *e = gst_element_factory_make("nvof", NULL);
    CHECK(e != NULL, "factory nvof");
    return e;
}

static GstElement *make_vis(void)
{
    GstElement *e = gst_element_factory_make("nvofvisual", NULL);
    CHECK(e != NULL, "factory nvofvisual");
    return e;
}

static void test_factory(void)
{
    GstElement *e = make_of();
    GstElementFactory *f;
    GstPad *p;
    if (!e)
        return;
    CHECK(g_strcmp0(G_OBJECT_TYPE_NAME(e), "GstNvOf") == 0, "GType name GstNvOf");
    f = gst_element_get_factory(e);
    CHECK(f && gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
          "nvof rank PRIMARY");
    p = gst_element_get_static_pad(e, "sink");
    CHECK(p != NULL, "nvof sink");
    if (p)
        gst_object_unref(p);
    p = gst_element_get_static_pad(e, "src");
    CHECK(p != NULL, "nvof src");
    if (p)
        gst_object_unref(p);
    gst_object_unref(e);
}

static void test_visual_factory(void)
{
    GstElement *e = make_vis();
    GstPad *p;
    if (!e)
        return;
    CHECK(g_strcmp0(G_OBJECT_TYPE_NAME(e), "GstNvOfVisual") == 0, "GType name GstNvOfVisual");
    p = gst_element_get_static_pad(e, "sink");
    CHECK(p != NULL, "nvofvisual sink");
    if (p)
        gst_object_unref(p);
    gst_object_unref(e);
}

static void test_properties_exist(void)
{
    GstElement *e = make_of();
    static const char *names[] = {"gpu-id", "dump-of-meta", "preset-level", "pool-size",
                                  "grid-size"};
    int i;
    if (!e)
        return;
    for (i = 0; i < (int)G_N_ELEMENTS(names); i++) {
        GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), names[i]);
        CHECK(ps != NULL, names[i]);
    }
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(e), "raft-model") == NULL,
          "no invented GObject key");
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_of();
    guint gpu = 99, pool = 0, grid = 99, preset = 99;
    gboolean dump = TRUE;
    if (!e)
        return;
    g_object_get(e, "gpu-id", &gpu, "dump-of-meta", &dump, "preset-level", &preset, "pool-size",
                 &pool, "grid-size", &grid, NULL);
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(dump == FALSE, "dump-of-meta default false");
    CHECK(preset == 0, "preset-level default 0 (FAST)");
    CHECK(pool == 7, "pool-size default 7");
    CHECK(grid == 0, "grid-size default 0 (4x4)");
    g_object_set(e, "gpu-id", 2u, "dump-of-meta", TRUE, "preset-level", 2u, "pool-size", 3u,
                 "grid-size", 0u, NULL);
    gpu = 0;
    dump = FALSE;
    preset = 0;
    pool = 0;
    grid = 1;
    g_object_get(e, "gpu-id", &gpu, "dump-of-meta", &dump, "preset-level", &preset, "pool-size",
                 &pool, "grid-size", &grid, NULL);
    CHECK(gpu == 2, "gpu-id roundtrip");
    CHECK(dump == TRUE, "dump-of-meta roundtrip");
    CHECK(preset == 2, "preset-level roundtrip");
    CHECK(pool == 3, "pool-size roundtrip");
    CHECK(grid == 0, "grid-size roundtrip");
    gst_object_unref(e);
}

static void test_visual_properties(void)
{
    GstElement *e = make_vis();
    guint gpu = 99;
    if (!e)
        return;
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(e), "gpu-id") != NULL, "visual gpu-id");
    g_object_get(e, "gpu-id", &gpu, NULL);
    CHECK(gpu == 0, "visual gpu-id default 0");
    g_object_set(e, "gpu-id", 1u, NULL);
    g_object_get(e, "gpu-id", &gpu, NULL);
    CHECK(gpu == 1, "visual gpu-id roundtrip");
    gst_object_unref(e);
}

static void test_caps_nv12_rgba(void)
{
    GstElement *e = make_of();
    GstPad *sink;
    GstCaps *sc;
    gchar *s;
    if (!e)
        return;
    sink = gst_element_get_static_pad(e, "sink");
    CHECK(sink != NULL, "sink pad");
    sc = gst_pad_query_caps(sink, NULL);
    s = gst_caps_to_string(sc);
    CHECK(s && strstr(s, "NV12"), "sink NV12");
    CHECK(s && strstr(s, "RGBA"), "sink RGBA");
    g_free(s);
    gst_caps_unref(sc);
    gst_object_unref(sink);
    gst_object_unref(e);
}

static NvDsOpticalFlowMeta *find_of(GstBuffer *buf)
{
    return of_meta_from_buffer(buf);
}

static void test_moving_block(void)
{
    GstElement *e = make_of();
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *f1, *f2, *o1, *o2;
    NvDsOpticalFlowMeta *of;
    NvOFFlowVector *mv;
    unsigned gx, gy, cols, rows, hits = 0, bg_big = 0;
    if (!e)
        return;
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    caps = rgba_caps(FRAME_W, FRAME_H);
    CHECK(push_preamble(push, caps, "nvof"), "preamble");
    f1 = make_rgba_block(FRAME_W, FRAME_H, BLOCK1_X, BLOCK1_Y, 0);
    f2 = make_rgba_block(FRAME_W, FRAME_H, BLOCK2_X, BLOCK2_Y, GST_SECOND / 30);
    CHECK(f1 && f2, "host RGBA frames");
    if (f1)
        CHECK(gst_pad_push(push, f1) == GST_FLOW_OK, "push f1");
    o1 = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(o1 != NULL, "first frame emitted");
    if (f2)
        CHECK(gst_pad_push(push, f2) == GST_FLOW_OK, "push f2");
    o2 = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(o2 != NULL, "second frame emitted");
    if (o2) {
        of = find_of(o2);
        CHECK(of != NULL, "NvDsOpticalFlowMeta on second frame");
        if (of) {
            CHECK(of->mv_size == sizeof(NvOFFlowVector), "mv_size");
            CHECK(of->cols == (unsigned)(FRAME_W / 4), "cols = width/4");
            CHECK(of->rows == (unsigned)(FRAME_H / 4), "rows = height/4");
            CHECK(of->data != NULL, "flow data");
            cols = of->cols;
            rows = of->rows;
            mv = (NvOFFlowVector *)of->data;
            /* Union of block positions in 4×4 cells: x 8..31 → gx 2..7, y 16..31 → gy 4..7. */
            for (gy = 4; gy < 8 && gy < rows; gy++) {
                for (gx = 2; gx < 8 && gx < cols; gx++) {
                    if (abs((int)mv[gy * cols + gx].flowx) > 16)
                        hits++;
                }
            }
            CHECK(hits >= 4, "non-zero flowx in moving-block region");
            if (mv && rows && cols) {
                if (abs((int)mv[0].flowx) > 32 || abs((int)mv[0].flowy) > 32)
                    bg_big++;
                CHECK(bg_big == 0, "corner background near-zero flow");
            }
        }
        gst_buffer_unref(o2);
    }
    if (o1)
        gst_buffer_unref(o1);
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
}

static void test_batch_user_meta(void)
{
    GstElement *e = make_of();
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *f1, *f2, *o1, *o2;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *frame;
    NvDsOpticalFlowMeta *of = NULL;
    GList *l;
    if (!e)
        return;
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    caps = rgba_caps(FRAME_W, FRAME_H);
    CHECK(push_preamble(push, caps, "nvof-batch"), "preamble");
    f1 = make_rgba_block(FRAME_W, FRAME_H, BLOCK1_X, BLOCK1_Y, 0);
    f2 = make_rgba_block(FRAME_W, FRAME_H, BLOCK2_X, BLOCK2_Y, GST_SECOND / 30);
    if (f1) {
        batch = nvds_create_batch_meta(1);
        frame = nvds_acquire_frame_meta_from_pool(batch);
        nvds_add_frame_meta_to_batch(batch, frame);
        {
            NvDsMeta *m = gst_buffer_add_nvds_meta(f1, batch, NULL, nvds_batch_meta_copy_func,
                                                   nvds_batch_meta_release_func);
            CHECK(m != NULL, "attach batch f1");
            if (m)
                m->meta_type = NVDS_BATCH_GST_META;
        }
    }
    if (f2) {
        batch = nvds_create_batch_meta(1);
        frame = nvds_acquire_frame_meta_from_pool(batch);
        nvds_add_frame_meta_to_batch(batch, frame);
        {
            NvDsMeta *m = gst_buffer_add_nvds_meta(f2, batch, NULL, nvds_batch_meta_copy_func,
                                                   nvds_batch_meta_release_func);
            CHECK(m != NULL, "attach batch f2");
            if (m)
                m->meta_type = NVDS_BATCH_GST_META;
        }
    }
    if (f1)
        CHECK(gst_pad_push(push, f1) == GST_FLOW_OK, "push batched f1");
    o1 = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    if (f2)
        CHECK(gst_pad_push(push, f2) == GST_FLOW_OK, "push batched f2");
    o2 = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(o2 != NULL, "batched second frame");
    if (o2) {
        batch = gst_buffer_get_nvds_batch_meta(o2);
        CHECK(batch != NULL, "batch meta preserved");
        if (batch && batch->frame_meta_list) {
            frame = (NvDsFrameMeta *)batch->frame_meta_list->data;
            for (l = frame->frame_user_meta_list; l; l = l->next) {
                NvDsUserMeta *um = (NvDsUserMeta *)l->data;
                if (um && um->base_meta.meta_type == NVDS_OPTICAL_FLOW_META)
                    of = (NvDsOpticalFlowMeta *)um->user_meta_data;
            }
            CHECK(of != NULL, "NVDS_OPTICAL_FLOW_META on frame_user_meta_list");
            if (of)
                CHECK(of->data != NULL, "batched flow data");
        }
        gst_buffer_unref(o2);
    }
    if (o1)
        gst_buffer_unref(o1);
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
}

static GstBuffer *make_rgba_gray(gint w, gint h, guint8 v)
{
    GstVideoInfo info;
    GstMapInfo map;
    GstBuffer *buf;
    gint x, y;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf)
        return NULL;
    if (!gst_buffer_map(buf, &map, GST_MAP_WRITE)) {
        gst_buffer_unref(buf);
        return NULL;
    }
    for (y = 0; y < h; y++) {
        guint8 *row = map.data + y * info.stride[0];
        for (x = 0; x < w; x++) {
            row[x * 4 + 0] = v;
            row[x * 4 + 1] = v;
            row[x * 4 + 2] = v;
            row[x * 4 + 3] = 255;
        }
    }
    gst_buffer_unmap(buf, &map);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, w, h);
    GST_BUFFER_PTS(buf) = 0;
    return buf;
}

static int rgba_at(GstBuffer *buf, gint w, gint h, gint x, gint y, guint8 out[4])
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 *p;
    gint stride;
    memset(out, 0, 4);
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 0;
    p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
    stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
    memcpy(out, p + y * stride + x * 4, 4);
    gst_video_frame_unmap(&f);
    return 1;
}

static void test_visual_colorwheel(void)
{
    GstElement *e = make_vis();
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *in, *out;
    NvDsOpticalFlowMeta *of;
    NvOFFlowVector *mv;
    guint8 px[4];
    unsigned i, n;
    if (!e)
        return;
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link visual sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link visual src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "visual playing");
    caps = rgba_caps(32, 16);
    CHECK(push_preamble(push, caps, "nvofvisual"), "visual preamble");
    in = make_rgba_gray(32, 16, 40);
    CHECK(in != NULL, "visual input");
    of = of_meta_new(16 / 4, 32 / 4, 1);
    CHECK(of && of->data, "synthetic OF meta");
    if (of && of->data) {
        mv = (NvOFFlowVector *)of->data;
        n = of->rows * of->cols;
        for (i = 0; i < n; i++) {
            mv[i].flowx = (short)(8 * 32);
            mv[i].flowy = 0;
        }
        of_meta_attach(in, of);
    }
    if (in)
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push visual");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "visual emitted");
    if (out) {
        CHECK(rgba_at(out, 32, 16, 8, 4, px), "read visual pixel");
        CHECK(!(px[0] == px[1] && px[1] == px[2]), "color-wheel not gray");
        CHECK(px[0] > 0 || px[1] > 0 || px[2] > 0, "color-wheel non-black");
        gst_buffer_unref(out);
    }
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
}

/* Optical flow describes the current frame. Reattaching it must replace an
 * older value, and a copied buffer must own its own vectors and costs. */
static guint count_frame_of_meta(NvDsFrameMeta *frame)
{
    GList *l;
    guint count = 0;

    if (!frame)
        return 0;
    for (l = frame->frame_user_meta_list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (um && um->base_meta.meta_type == NVDS_OPTICAL_FLOW_META)
            count++;
    }
    return count;
}

static NvDsOpticalFlowMeta *frame_of_meta(NvDsFrameMeta *frame)
{
    GList *l;
    for (l = frame ? frame->frame_user_meta_list : NULL; l; l = l->next) {
        NvDsUserMeta *um = l->data;
        if (um && um->base_meta.meta_type == NVDS_OPTICAL_FLOW_META)
            return um->user_meta_data;
    }
    return NULL;
}

static guint count_buffer_of_meta(GstBuffer *buf)
{
    gpointer state = NULL;
    GstMeta *gm;
    guint count = 0;

    while ((gm = gst_buffer_iterate_meta(buf, &state))) {
        NvDsMeta *m;
        if (!gm->info || gm->info->api != NVDS_META_API_TYPE)
            continue;
        m = (NvDsMeta *)gm;
        if (m->meta_type == (gint)NVDS_OPTICAL_FLOW_META)
            count++;
    }
    return count;
}

static void test_of_meta_replace_without_batch(void)
{
    GstBuffer *buf = gst_buffer_new();
    NvDsOpticalFlowMeta *first = of_meta_new(1, 1, 3);
    NvDsOpticalFlowMeta *second = of_meta_new(1, 1, 4);
    NvDsOpticalFlowMeta *current;

    CHECK(buf && first && second, "allocate unbatched OF metadata test");
    if (!buf || !first || !second) {
        if (buf)
            gst_buffer_unref(buf);
        of_meta_free(first);
        of_meta_free(second);
        return;
    }
    of_meta_attach(buf, first);
    of_meta_attach(buf, second);
    current = of_meta_from_buffer(buf);
    CHECK(current && current->frame_num == 4, "latest unbatched OF metadata visible");
    CHECK(count_buffer_of_meta(buf) == 1, "one OF GstMeta per buffer");
    gst_buffer_unref(buf);
}

static void test_of_meta_replacement_copy(void)
{
    GstBuffer *buf = gst_buffer_new();
    GstBuffer *copy;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    NvDsMeta *gm;
    NvDsOpticalFlowMeta *first, *second, *current, *copied;
    NvDsBatchMeta *copied_batch;

    CHECK(buf != NULL && batch != NULL && frame != NULL, "allocate OF metadata test");
    if (!buf || !batch || !frame)
        return;
    nvds_add_frame_meta_to_batch(batch, frame);
    gm = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                  nvds_batch_meta_release_func);
    CHECK(gm != NULL, "attach batch metadata for OF replacement");
    if (!gm) {
        gst_buffer_unref(buf);
        return;
    }
    gm->meta_type = NVDS_BATCH_GST_META;

    first = of_meta_new(1, 1, 1);
    second = of_meta_new(1, 1, 2);
    CHECK(first != NULL && second != NULL, "allocate OF vectors");
    if (!first || !second) {
        of_meta_free(first);
        of_meta_free(second);
        gst_buffer_unref(buf);
        return;
    }
    ((NvOFFlowVector *)first->data)[0].flowx = 32;
    ((NvOFFlowVector *)second->data)[0].flowx = 64;
    ((unsigned int *)second->cost)[0] = 19;
    of_meta_attach(buf, first);
    of_meta_attach(buf, second);

    current = of_meta_from_buffer(buf);
    CHECK(current != NULL && current->frame_num == 2, "current frame uses latest OF metadata");
    CHECK(count_frame_of_meta(frame) == 1, "one OF user metadata entry per frame");
    CHECK(count_buffer_of_meta(buf) == 1, "one OF GstMeta on batched buffer");
    if (current) {
        CHECK(((NvOFFlowVector *)current->data)[0].flowx == 64, "latest motion vector visible");
        CHECK(((unsigned int *)current->cost)[0] == 19, "latest motion cost visible");
    }

    copy = gst_buffer_copy_deep(buf);
    CHECK(copy != NULL, "copy OF buffer");
    copied = copy ? of_meta_from_buffer(copy) : NULL;
    CHECK(copied != NULL && copied != current, "copied buffer owns independent OF metadata");
    if (copied) {
        CHECK(copied->frame_num == 2, "copied OF frame number");
        CHECK(((NvOFFlowVector *)copied->data)[0].flowx == 64, "copied motion vector");
        CHECK(((unsigned int *)copied->cost)[0] == 19, "copied motion cost");
    }
    copied_batch = copy ? gst_buffer_get_nvds_batch_meta(copy) : NULL;
    CHECK(copied_batch != NULL, "copied batch metadata");
    if (copied_batch && copied_batch->frame_meta_list)
        CHECK(count_frame_of_meta((NvDsFrameMeta *)copied_batch->frame_meta_list->data) == 1,
              "copied frame has one OF user metadata entry");
    if (current && copied) {
        ((NvOFFlowVector *)current->data)[0].flowx = 0;
        CHECK(((NvOFFlowVector *)copied->data)[0].flowx == 64,
              "copied OF vectors do not alias source");
    }
    if (copy)
        gst_buffer_unref(copy);
    gst_buffer_unref(buf);
}

/* The public nvof contract places flow on each NvDsFrameMeta. Reordering a
 * batch must not exchange motion histories between source IDs. */
static void free_test_surface(gpointer data)
{
    NvBufSurfaceDestroy((NvBufSurface *)data);
}

static GstBuffer *make_two_source_batch(gboolean reversed, gboolean moved)
{
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *surf = NULL;
    NvDsBatchMeta *batch;
    GstVideoInfo info;
    GstBuffer *buf;
    guint slot;

    p.width = FRAME_W;
    p.height = FRAME_H;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&surf, 2, &p) != 0)
        return NULL;
    surf->numFilled = 2;
    for (slot = 0; slot < 2; slot++) {
        guint source = reversed ? 1 - slot : slot;
        guint8 *pixels;
        gint stride;
        if (NvBufSurfaceMap(surf, (int)slot, -1, NVBUF_MAP_WRITE) != 0) {
            NvBufSurfaceDestroy(surf);
            return NULL;
        }
        pixels = (guint8 *)surf->surfaceList[slot].mappedAddr.addr[0];
        stride = (gint)surf->surfaceList[slot].planeParams.pitch[0];
        paint_block(pixels, stride, FRAME_W, FRAME_H, source == 1 && moved ? BLOCK2_X : BLOCK1_X,
                    BLOCK1_Y);
        NvBufSurfaceUnMap(surf, (int)slot, -1);
    }
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, FRAME_W, FRAME_H);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf) {
        NvBufSurfaceDestroy(surf);
        return NULL;
    }
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, FRAME_W,
                              FRAME_H);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              surf, free_test_surface);
    batch = nvds_create_batch_meta(2);
    for (slot = 0; slot < 2; slot++) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->batch_id = slot;
        frame->source_id = reversed ? 1 - slot : slot;
        frame->frame_num = moved ? 2 : 1;
        nvds_add_frame_meta_to_batch(batch, frame);
    }
    {
        NvDsMeta *meta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                                  nvds_batch_meta_release_func);
        if (!meta) {
            nvds_destroy_batch_meta(batch);
            gst_buffer_unref(buf);
            return NULL;
        }
        meta->meta_type = NVDS_BATCH_GST_META;
    }
    return buf;
}

static void test_batched_source_flow(void)
{
    GstElement *e = make_of();
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *first, *second, *out, *copy;
    NvDsBatchMeta *batch, *copied_batch;
    GList *l;
    guint moving_hits = 0, static_hits = 0;

    if (!e)
        return;
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link batched sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link batched src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "batched playing");
    caps = rgba_caps(FRAME_W, FRAME_H);
    CHECK(push_preamble(push, caps, "nvof-two-sources"), "batched preamble");
    first = make_two_source_batch(FALSE, FALSE);
    second = make_two_source_batch(TRUE, TRUE);
    CHECK(first && second, "two CPU batch buffers");
    if (first)
        CHECK(gst_pad_push(push, first) == GST_FLOW_OK, "push first batch");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "first batch emitted");
    if (out)
        gst_buffer_unref(out);
    if (second)
        CHECK(gst_pad_push(push, second) == GST_FLOW_OK, "push reordered batch");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "reordered batch emitted");
    batch = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    CHECK(batch != NULL, "reordered batch metadata retained");
    for (l = batch ? batch->frame_meta_list : NULL; l; l = l->next) {
        NvDsFrameMeta *frame = l->data;
        NvDsOpticalFlowMeta *of = frame_of_meta(frame);
        guint i, hits = 0;
        CHECK(count_frame_of_meta(frame) == 1, "one flow entry per source frame");
        if (!of || !of->data)
            continue;
        CHECK(of->frame_num == (unsigned long)frame->frame_num,
              "flow frame number identifies its source frame");
        for (i = 0; i < of->rows * of->cols; i++) {
            NvOFFlowVector *mv = of->data;
            if (abs((int)mv[i].flowx) > 16)
                hits++;
        }
        if (frame->source_id == 1)
            moving_hits = hits;
        else
            static_hits = hits;
    }
    CHECK(moving_hits >= 4, "moving source owns motion vectors after reorder");
    CHECK(static_hits == 0, "stationary source keeps its own history");
    copy = out ? gst_buffer_copy_deep(out) : NULL;
    copied_batch = copy ? gst_buffer_get_nvds_batch_meta(copy) : NULL;
    CHECK(copied_batch != NULL, "two-source flow survives buffer copy");
    for (l = copied_batch ? copied_batch->frame_meta_list : NULL; l; l = l->next) {
        NvDsFrameMeta *copied_frame = l->data;
        NvDsOpticalFlowMeta *copied_flow = frame_of_meta(copied_frame);
        GList *original;
        CHECK(count_frame_of_meta(copied_frame) == 1, "copied frame keeps one flow entry");
        for (original = batch->frame_meta_list; original; original = original->next) {
            NvDsFrameMeta *source_frame = original->data;
            NvDsOpticalFlowMeta *source_flow;
            if (source_frame->source_id != copied_frame->source_id)
                continue;
            source_flow = frame_of_meta(source_frame);
            CHECK(copied_flow && source_flow && copied_flow != source_flow,
                  "copied source owns independent flow metadata");
            if (copied_flow && source_flow) {
                CHECK(copied_flow->data != source_flow->data,
                      "copied source owns independent vectors");
                CHECK(copied_flow->cost != source_flow->cost,
                      "copied source owns independent costs");
            }
        }
    }
    if (copy)
        gst_buffer_unref(copy);
    if (out)
        gst_buffer_unref(out);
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
}

/* grid-size 0/3/4 → 4px, 1 → 1px, 2 → 2px. A 2px shift of a 2×2 patch
 * lands on column (x/2) only when the matcher uses that block. */
static unsigned grid_divisor(guint grid)
{
    if (grid == 1)
        return 1;
    if (grid == 2)
        return 2;
    return 4;
}

static void test_grid_size_meta(guint grid)
{
    GstElement *e = make_of();
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *f1, *f2, *o1, *o2;
    NvDsOpticalFlowMeta *of;
    unsigned div = grid_divisor(grid);
    char msg[96];
    if (!e)
        return;
    g_object_set(e, "grid-size", grid, NULL);
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link grid sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link grid src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "grid playing");
    caps = rgba_caps(FRAME_W, FRAME_H);
    CHECK(push_preamble(push, caps, "nvof-grid"), "grid preamble");
    /* 2×2 patch translates by +2px. On a 2px grid that is column 3, row 2. */
    f1 = make_rgba_patch(FRAME_W, FRAME_H, 4, 4, 2, 2, 0);
    f2 = make_rgba_patch(FRAME_W, FRAME_H, 6, 4, 2, 2, GST_SECOND / 30);
    CHECK(f1 && f2, "grid-size frames");
    if (f1)
        CHECK(gst_pad_push(push, f1) == GST_FLOW_OK, "push grid f1");
    o1 = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    if (f2)
        CHECK(gst_pad_push(push, f2) == GST_FLOW_OK, "push grid f2");
    o2 = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(o2 != NULL, "grid second frame");
    if (o2) {
        of = find_of(o2);
        snprintf(msg, sizeof msg, "grid-size=%u publishes OF meta", grid);
        CHECK(of != NULL, msg);
        if (of) {
            snprintf(msg, sizeof msg, "grid-size=%u cols = width/%u", grid, div);
            CHECK(of->cols == (unsigned)(FRAME_W / div), msg);
            snprintf(msg, sizeof msg, "grid-size=%u rows = height/%u", grid, div);
            CHECK(of->rows == (unsigned)(FRAME_H / div), msg);
            if (grid == 2 && of->data && of->cols == (unsigned)(FRAME_W / 2) &&
                of->rows == (unsigned)(FRAME_H / 2)) {
                NvOFFlowVector *mv = (NvOFFlowVector *)of->data;
                int flowx = (int)mv[2 * of->cols + 3].flowx;
                snprintf(msg, sizeof msg, "grid-size=2 tracks 2px shift at column 3 (flowx=%d)",
                         flowx);
                CHECK(flowx == 64, msg);
            }
        }
        gst_buffer_unref(o2);
    }
    if (o1)
        gst_buffer_unref(o1);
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
}

static void test_grid_sizes(void)
{
    static const guint grids[] = {0, 1, 2, 3, 4};
    int i;
    for (i = 0; i < (int)G_N_ELEMENTS(grids); i++)
        test_grid_size_meta(grids[i]);
}

/* A 2px grid's vector at column 1 colors pixel x=2, not pixel x=4. */
static void test_visual_grid_column(void)
{
    GstElement *e = make_vis();
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *in, *out;
    NvDsOpticalFlowMeta *of;
    NvOFFlowVector *mv;
    guint8 at_block[4], at_four[4], at_zero[4];
    unsigned gy;
    const int w = 32, h = 16, block = 2;
    char msg[128];
    if (!e)
        return;
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link wheel sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link wheel src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "wheel playing");
    caps = rgba_caps(w, h);
    CHECK(push_preamble(push, caps, "nvofvisual-grid"), "wheel preamble");
    in = make_rgba_gray(w, h, 0);
    CHECK(in != NULL, "wheel input");
    of = of_meta_new((unsigned)(h / block), (unsigned)(w / block), 1);
    CHECK(of && of->data && of->cols > 1, "2px OF meta");
    if (of && of->data) {
        mv = (NvOFFlowVector *)of->data;
        for (gy = 0; gy < of->rows; gy++)
            mv[gy * of->cols + 1].flowx = (short)(8 * 32);
        of_meta_attach(in, of);
    }
    if (in)
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push wheel");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "wheel emitted");
    if (out) {
        CHECK(rgba_at(out, w, h, block, 0, at_block), "read x=block");
        CHECK(rgba_at(out, w, h, 4, 0, at_four), "read x=4");
        CHECK(rgba_at(out, w, h, 0, 0, at_zero), "read x=0");
        snprintf(msg, sizeof msg, "2px grid column 1 colors x=%d (rgba %u,%u,%u)", block,
                 at_block[0], at_block[1], at_block[2]);
        CHECK(at_block[0] > 80 && at_block[0] > at_block[1] && at_block[0] > at_block[2], msg);
        snprintf(msg, sizeof msg, "2px grid column 1 does not color x=4 (rgba %u,%u,%u)",
                 at_four[0], at_four[1], at_four[2]);
        CHECK(!(at_four[0] > 80 && at_four[0] > at_four[1] && at_four[0] > at_four[2]), msg);
        snprintf(msg, sizeof msg, "2px grid column 0 stays black (rgba %u,%u,%u)", at_zero[0],
                 at_zero[1], at_zero[2]);
        CHECK(at_zero[0] == 0 && at_zero[1] == 0 && at_zero[2] == 0, msg);
        gst_buffer_unref(out);
    }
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
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvof_register(NULL), "register nvof");
    CHECK(gst_nvofvisual_register(NULL), "register nvofvisual");
    test_factory();
    test_visual_factory();
    test_properties_exist();
    test_property_defaults();
    test_visual_properties();
    test_caps_nv12_rgba();
    test_moving_block();
    test_batch_user_meta();
    test_of_meta_replacement_copy();
    test_of_meta_replace_without_batch();
    test_batched_source_flow();
    test_visual_colorwheel();
    test_grid_sizes();
    test_visual_grid_column();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvof: all checks passed\n");
    return 0;
}
