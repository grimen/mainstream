/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU extra for nvblender (#186). Dummy host pixels are zeros so a host
 * GstVideoFrame mix cannot produce mixed red/blue. SKIP without HIP /
 * without CUDA_DEVICE Create. CTest SKIP_REGULAR_EXPRESSION ^SKIP.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvblender.h"
#include "blender_hip.h"
#include "nvbufsurface.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GQuark nvq(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void surf_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

static int fill_slot_rgba(NvBufSurface *s, guint idx, guint8 r, guint8 g, guint8 b)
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
    for (y = 0; y < sp->planeParams.height[0]; y++) {
        guint8 *row = p + y * sp->planeParams.pitch[0];
        for (x = 0; x < sp->planeParams.width[0]; x++) {
            row[x * 4 + 0] = r;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = b;
            row[x * 4 + 3] = 255;
        }
    }
    NvBufSurfaceUnMap(s, (int)idx, -1);
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        return NvBufSurfaceSyncForDevice(s, (int)idx, -1) == 0;
    return 1;
}

static GstBuffer *make_device_rgba(guint w, guint h, guint host_w, guint host_h, guint8 r, guint8 g,
                                   guint8 b)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    GstVideoInfo info;
    GstBuffer *buf;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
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
    if (!fill_slot_rgba(s, 0, r, g, b)) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, (gint)host_w, (gint)host_h);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_buffer_memset(buf, 0, 0, info.size);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, host_w,
                              host_h);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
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

static GstPad *make_push_pad(const char *name)
{
    GstPad *pad = gst_pad_new(name, GST_PAD_SRC);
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

static guint8 px_at(GstBuffer *buf, gint w, gint h, gint x, gint y, gint c)
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 v = 0;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 0;
    {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        if (p && x >= 0 && y >= 0 && x < w && y < h)
            v = p[y * stride + x * 4 + c];
    }
    gst_video_frame_unmap(&f);
    return v;
}

static void test_device_blend(void)
{
    GstElement *b = gst_element_factory_make("nvblender", NULL);
    GstPad *sink0, *sink1, *src, *push0, *push1, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *red, *blue, *out;
    guint64 d2d0;
    CHECK(b != NULL, "factory");
    if (!b)
        return;
    sink0 = gst_element_get_static_pad(b, "sink_0");
    sink1 = gst_element_get_static_pad(b, "sink_1");
    src = gst_element_get_static_pad(b, "src");
    ctx.q = g_async_queue_new();
    push0 = make_push_pad("src0");
    push1 = make_push_pad("src1");
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push0, sink0) == GST_PAD_LINK_OK, "link 0");
    CHECK(gst_pad_link(push1, sink1) == GST_PAD_LINK_OK, "link 1");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(b, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    caps = rgba_caps(32, 32);
    CHECK(push_preamble(push0, caps, "g0") && push_preamble(push1, caps, "g1"), "preamble");
    red = make_device_rgba(32, 32, 32, 32, 255, 0, 0);
    blue = make_device_rgba(32, 32, 32, 32, 0, 0, 255);
    CHECK(red && blue, "CUDA_DEVICE RGBA pair");
    d2d0 = gst_nv_blender_hip_d2d_count();
    if (red && blue) {
        NvBufSurface *red_surf = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(red), nvq());
        NvBufSurface *blue_surf = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(blue), nvq());
        for (guint i = 0; i < 3; i++) {
            CHECK(gst_pad_push(push0, gst_buffer_ref(red)) == GST_FLOW_OK, "push red device");
            CHECK(gst_pad_push(push1, gst_buffer_ref(blue)) == GST_FLOW_OK, "push blue device");
            out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
            CHECK(out != NULL, "blended output");
            if (out) {
                guint8 r = px_at(out, 32, 32, 2, 2, 0);
                guint8 bb = px_at(out, 32, 32, 2, 2, 2);
                CHECK(r > 32 && r < 224, "HIP mixed red");
                CHECK(bb > 32 && bb < 224, "HIP mixed blue");
                gst_buffer_unref(out);
            }
            CHECK(red_surf->surfaceList[0].mappedAddr.cudaPtr == NULL,
                  "red device mapping released after blend");
            CHECK(blue_surf->surfaceList[0].mappedAddr.cudaPtr == NULL,
                  "blue device mapping released after blend");
        }
        CHECK(gst_nv_blender_hip_d2d_count() >= d2d0 + 3, "each pair used HIP D2D blend");
        gst_buffer_unref(red);
        gst_buffer_unref(blue);
    }
    else {
        if (red)
            gst_buffer_unref(red);
        if (blue)
            gst_buffer_unref(blue);
    }
    /* gpu-id selects the HIP device. An impossible ID must fail instead of
     * silently blending on the current device. */
    g_object_set(b, "gpu-id", 999u, NULL);
    red = make_device_rgba(32, 32, 32, 32, 255, 0, 0);
    blue = make_device_rgba(32, 32, 32, 32, 0, 0, 255);
    CHECK(red && blue, "invalid gpu-id pair allocated");
    if (red && blue) {
        CHECK(gst_pad_push(push0, red) == GST_FLOW_OK, "push red invalid gpu-id");
        CHECK(gst_pad_push(push1, blue) != GST_FLOW_OK, "reject invalid gpu-id");
        out = g_async_queue_timeout_pop(ctx.q, (guint64)200 * 1000);
        CHECK(out == NULL, "no output on wrong gpu-id");
        if (out)
            gst_buffer_unref(out);
    }
    g_object_set(b, "gpu-id", 0u, NULL);
    /* Device input smaller than negotiated caps cannot produce a valid 32x32
     * frame. The host payload is intentionally zero, so a silent CPU fallback
     * would fabricate an apparently successful black frame. */
    red = make_device_rgba(16, 16, 32, 32, 255, 0, 0);
    blue = make_device_rgba(32, 32, 32, 32, 0, 0, 255);
    CHECK(red && blue, "mismatched CUDA_DEVICE pair allocated");
    if (red && blue) {
        CHECK(gst_pad_push(push0, red) == GST_FLOW_OK, "push undersized red device");
        CHECK(gst_pad_push(push1, blue) != GST_FLOW_OK, "reject undersized device frame");
        out = g_async_queue_timeout_pop(ctx.q, (guint64)200 * 1000);
        CHECK(out == NULL, "no fabricated output after device error");
        if (out)
            gst_buffer_unref(out);
    }
    gst_element_set_state(b, GST_STATE_NULL);
    gst_pad_set_active(push0, FALSE);
    gst_pad_set_active(push1, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push0);
    gst_object_unref(push1);
    gst_object_unref(recv);
    gst_object_unref(sink0);
    gst_object_unref(sink1);
    gst_object_unref(src);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_object_unref(b);
}

int main(int argc, char **argv)
{
    GstBuffer *probe;
    gst_init(&argc, &argv);
    if (!gst_nv_blender_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(gst_nvblender_register(NULL), "register");
    probe = make_device_rgba(16, 16, 16, 16, 1, 2, 3);
    if (!probe) {
        printf("SKIP CUDA_DEVICE NvBufSurfaceCreate failed\n");
        return 0;
    }
    gst_buffer_unref(probe);
    test_device_blend();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvblender_gpu: all checks passed\n");
    return 0;
}
