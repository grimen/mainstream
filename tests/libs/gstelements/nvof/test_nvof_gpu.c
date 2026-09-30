/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU extra for nvof (#188). Dummy host pixels are zeros so a host
 * GstVideoFrame Farneback/block-match cannot produce non-zero flow.
 * SKIP without HIP / without CUDA_DEVICE Create. CTest SKIP_REGULAR_EXPRESSION ^SKIP.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvof.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "nvds_opticalflow_meta.h"
#include "of_hip.h"
#include "of_meta.h"

#ifdef __HIP_PLATFORM_AMD__
#include <hip/hip_runtime_api.h>
#endif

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

static GQuark nvq(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void surf_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

static int fill_block_rgba(NvBufSurface *s, guint idx, gint bx, gint by)
{
    NvBufSurfaceParams *sp;
    guint8 *p;
    guint x, y;
    if (!s || idx >= s->batchSize)
        return 0;
    if (NvBufSurfaceMap(s, (int)idx, -1, NVBUF_MAP_WRITE) != 0)
        return 0;
    sp = &s->surfaceList[idx];
    p = (guint8 *)sp->mappedAddr.addr[0];
    if (!p) {
        NvBufSurfaceUnMap(s, (int)idx, -1);
        return 0;
    }
    for (y = 0; y < sp->planeParams.height[0]; y++)
        memset(p + y * sp->planeParams.pitch[0], 0, sp->planeParams.width[0] * 4);
    for (y = (guint)by; y < (guint)(by + BLOCK) && y < sp->planeParams.height[0]; y++) {
        for (x = (guint)bx; x < (guint)(bx + BLOCK) && x < sp->planeParams.width[0]; x++) {
            guint8 *px = p + y * sp->planeParams.pitch[0] + x * 4;
            px[0] = 220;
            px[1] = 220;
            px[2] = 220;
            px[3] = 255;
        }
    }
    NvBufSurfaceUnMap(s, (int)idx, -1);
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        return NvBufSurfaceSyncForDevice(s, (int)idx, -1) == 0;
    return 1;
}

static GstBuffer *make_device_rgba(guint w, guint h, gint bx, gint by, GstClockTime pts)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    GstVideoInfo info;
    GstBuffer *buf;
    memset(&p, 0, sizeof(p));
    p.width = (gint)w;
    p.height = (gint)h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    if (s->memType != NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = 1;
    if (!fill_block_rgba(s, 0, bx, by)) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, (gint)w, (gint)h);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_buffer_memset(buf, 0, 0, info.size);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, w, h);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

/* Batched HIP output must carry the vector map for each source's own slot. */
static GstBuffer *make_device_batch(gboolean reversed, gboolean moved)
{
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *s = NULL;
    NvDsBatchMeta *batch;
    GstVideoInfo info;
    GstBuffer *buf;
    guint slot;
    p.width = FRAME_W;
    p.height = FRAME_H;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    if (NvBufSurfaceCreate(&s, 2, &p) != 0)
        return NULL;
    s->numFilled = 2;
    for (slot = 0; slot < 2; slot++) {
        guint source = reversed ? 1 - slot : slot;
        if (!fill_block_rgba(s, slot, source == 1 && moved ? BLOCK2_X : BLOCK1_X, BLOCK1_Y)) {
            NvBufSurfaceDestroy(s);
            return NULL;
        }
    }
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, FRAME_W, FRAME_H);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_buffer_memset(buf, 0, 0, info.size);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, FRAME_W,
                              FRAME_H);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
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

static gboolean push_preamble(GstPad *src, GstCaps *caps)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(src, gst_event_new_stream_start("nvof-hip")))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static int host_dummy_zero(GstBuffer *buf, gint w, gint h)
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 *p;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 0;
    p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
    if (!p || p[0] || p[1] || p[2]) {
        gst_video_frame_unmap(&f);
        return 0;
    }
    gst_video_frame_unmap(&f);
    return 1;
}

static void test_device_moving_block(void)
{
    GstElement *e;
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *f1, *f2, *o1, *o2;
    NvDsOpticalFlowMeta *of;
    NvOFFlowVector *mv;
    unsigned gx, gy, cols, rows, hits = 0;
    guint64 hits0;

    printf("test CUDA_DEVICE HIP moving-block flow\n");
    e = gst_element_factory_make("nvof", NULL);
    CHECK(e != NULL, "factory nvof");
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
    CHECK(push_preamble(push, caps), "preamble");

    f1 = make_device_rgba(FRAME_W, FRAME_H, BLOCK1_X, BLOCK1_Y, 0);
    f2 = make_device_rgba(FRAME_W, FRAME_H, BLOCK2_X, BLOCK2_Y, GST_SECOND / 30);
    CHECK(f1 != NULL, "CUDA_DEVICE f1");
    CHECK(f2 != NULL, "CUDA_DEVICE f2");
    CHECK(host_dummy_zero(f1, FRAME_W, FRAME_H), "f1 GstVideoFrame dummy zeros");
    CHECK(host_dummy_zero(f2, FRAME_W, FRAME_H), "f2 GstVideoFrame dummy zeros");
    hits0 = gst_nv_of_hip_hits();
    if (f1)
        CHECK(gst_pad_push(push, f1) == GST_FLOW_OK, "push f1");
    o1 = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    if (f2)
        CHECK(gst_pad_push(push, f2) == GST_FLOW_OK, "push f2");
    o2 = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(o2 != NULL, "second frame emitted");
    if (o2) {
        of = of_meta_from_buffer(o2);
        CHECK(of != NULL, "OF meta");
        CHECK(gst_nv_of_hip_hits() > hits0, "HIP flow path used");
        if (of && of->data) {
            cols = of->cols;
            rows = of->rows;
            mv = (NvOFFlowVector *)of->data;
            for (gy = 4; gy < 8 && gy < rows; gy++) {
                for (gx = 2; gx < 8 && gx < cols; gx++) {
                    if (abs((int)mv[gy * cols + gx].flowx) > 16)
                        hits++;
                }
            }
            CHECK(hits >= 4, "HIP non-zero flowx in moving-block region");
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

/* 2×2 patch translates by +2. grid-size=2 must publish width/2 columns and
 * the S10.5 vector (+2 → 64) at that cell. A 4px matcher leaves it at 0. */
static int fill_patch_rgba(NvBufSurface *s, guint idx, gint bx, gint by, gint bw, gint bh)
{
    NvBufSurfaceParams *sp;
    guint8 *p;
    gint x, y;
    if (!s || idx >= s->batchSize)
        return 0;
    if (NvBufSurfaceMap(s, (int)idx, -1, NVBUF_MAP_WRITE) != 0)
        return 0;
    sp = &s->surfaceList[idx];
    p = (guint8 *)sp->mappedAddr.addr[0];
    if (!p) {
        NvBufSurfaceUnMap(s, (int)idx, -1);
        return 0;
    }
    for (y = 0; y < (gint)sp->planeParams.height[0]; y++)
        memset(p + y * sp->planeParams.pitch[0], 0, sp->planeParams.width[0] * 4);
    for (y = by; y < by + bh && y < (gint)sp->planeParams.height[0]; y++) {
        if (y < 0)
            continue;
        for (x = bx; x < bx + bw && x < (gint)sp->planeParams.width[0]; x++) {
            guint8 *px;
            if (x < 0)
                continue;
            px = p + y * sp->planeParams.pitch[0] + x * 4;
            px[0] = 220;
            px[1] = 220;
            px[2] = 220;
            px[3] = 255;
        }
    }
    NvBufSurfaceUnMap(s, (int)idx, -1);
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        return NvBufSurfaceSyncForDevice(s, (int)idx, -1) == 0;
    return 1;
}

static GstBuffer *make_device_patch(guint w, guint h, gint bx, gint by, gint bw, gint bh,
                                    GstClockTime pts)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    GstVideoInfo info;
    GstBuffer *buf;
    memset(&p, 0, sizeof(p));
    p.width = (gint)w;
    p.height = (gint)h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    if (s->memType != NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = 1;
    if (!fill_patch_rgba(s, 0, bx, by, bw, bh)) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, (gint)w, (gint)h);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_buffer_memset(buf, 0, 0, info.size);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, w, h);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static void test_device_grid_size_two(void)
{
    GstElement *e;
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *f1, *f2, *o1, *o2;
    NvDsOpticalFlowMeta *of;
    guint64 hits0;

    printf("test CUDA_DEVICE grid-size=2\n");
    e = gst_element_factory_make("nvof", NULL);
    CHECK(e != NULL, "factory nvof");
    if (!e)
        return;
    g_object_set(e, "grid-size", 2u, NULL);
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link grid sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link grid src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "grid playing");
    caps = rgba_caps(FRAME_W, FRAME_H);
    CHECK(push_preamble(push, caps), "grid preamble");
    f1 = make_device_patch(FRAME_W, FRAME_H, 4, 4, 2, 2, 0);
    f2 = make_device_patch(FRAME_W, FRAME_H, 6, 4, 2, 2, GST_SECOND / 30);
    CHECK(f1 != NULL, "CUDA_DEVICE grid f1");
    CHECK(f2 != NULL, "CUDA_DEVICE grid f2");
    CHECK(host_dummy_zero(f1, FRAME_W, FRAME_H), "grid f1 GstVideoFrame dummy zeros");
    CHECK(host_dummy_zero(f2, FRAME_W, FRAME_H), "grid f2 GstVideoFrame dummy zeros");
    hits0 = gst_nv_of_hip_hits();
    if (f1)
        CHECK(gst_pad_push(push, f1) == GST_FLOW_OK, "push grid f1");
    o1 = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    if (f2)
        CHECK(gst_pad_push(push, f2) == GST_FLOW_OK, "push grid f2");
    o2 = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(o2 != NULL, "grid second frame emitted");
    if (o2) {
        of = of_meta_from_buffer(o2);
        CHECK(of != NULL, "HIP grid-size=2 OF meta");
        CHECK(gst_nv_of_hip_hits() > hits0, "HIP grid-size=2 path used");
        if (of) {
            CHECK(of->cols == (unsigned)(FRAME_W / 2), "HIP grid-size=2 cols = width/2");
            CHECK(of->rows == (unsigned)(FRAME_H / 2), "HIP grid-size=2 rows = height/2");
            if (of->data && of->cols == (unsigned)(FRAME_W / 2) &&
                of->rows == (unsigned)(FRAME_H / 2)) {
                NvOFFlowVector *mv = (NvOFFlowVector *)of->data;
                int flowx = (int)mv[2 * of->cols + 3].flowx;
                char msg[96];
                snprintf(msg, sizeof msg, "HIP grid-size=2 tracks 2px shift at column 3 (flowx=%d)",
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

static void test_device_batch_source_flow(void)
{
    GstElement *e = gst_element_factory_make("nvof", NULL);
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *first, *second, *out;
    NvDsBatchMeta *batch;
    GList *l;
    guint moving_hits = 0, static_hits = 0;

    CHECK(e != NULL, "batch nvof factory");
    if (!e)
        return;
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link batch sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link batch src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "batch playing");
    caps = rgba_caps(FRAME_W, FRAME_H);
    CHECK(push_preamble(push, caps), "batch preamble");
    first = make_device_batch(FALSE, FALSE);
    second = make_device_batch(TRUE, TRUE);
    CHECK(first && second, "two device batches");
    if (first)
        CHECK(gst_pad_push(push, first) == GST_FLOW_OK, "push first device batch");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "first device batch emitted");
    if (out)
        gst_buffer_unref(out);
    if (second)
        CHECK(gst_pad_push(push, second) == GST_FLOW_OK, "push reordered device batch");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "reordered device batch emitted");
    batch = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    CHECK(batch != NULL, "device batch metadata retained");
    for (l = batch ? batch->frame_meta_list : NULL; l; l = l->next) {
        NvDsFrameMeta *frame = l->data;
        NvDsOpticalFlowMeta *of = NULL;
        GList *ul;
        guint i, entries = 0, hits = 0;
        for (ul = frame->frame_user_meta_list; ul; ul = ul->next) {
            NvDsUserMeta *um = ul->data;
            if (um->base_meta.meta_type == NVDS_OPTICAL_FLOW_META) {
                of = um->user_meta_data;
                entries++;
            }
        }
        CHECK(entries == 1, "one device flow entry per source frame");
        if (!of || !of->data)
            continue;
        CHECK(of->frame_num == (unsigned long)frame->frame_num,
              "device flow frame number identifies its source frame");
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
    CHECK(moving_hits >= 4, "device moving source owns motion vectors after reorder");
    CHECK(static_hits == 0, "device stationary source keeps its own history");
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

int main(int argc, char **argv)
{
    GstBuffer *probe;
    gst_init(&argc, &argv);
    if (!gst_nv_of_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(gst_nvof_register(NULL), "register");
    probe = make_device_rgba(FRAME_W, FRAME_H, BLOCK1_X, BLOCK1_Y, 0);
    if (!probe) {
        printf("SKIP CUDA_DEVICE NvBufSurfaceCreate failed\n");
        return 0;
    }
    gst_buffer_unref(probe);
    test_device_moving_block();
    test_device_batch_source_flow();
    test_device_grid_size_two();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvof_gpu: all checks passed\n");
    return 0;
}
