/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU extra for nvdsvideotemplate (#269). Identity custom-lib must not be
 * enough: dummy host GstBuffer pixels stay zeros so a host-only fill cannot
 * satisfy the device-pixel checks. HIP fill writes CUDA_DEVICE RGBA.
 *
 * SKIP without HIP / without CUDA_DEVICE Create.
 * CTest SKIP_REGULAR_EXPRESSION ^SKIP.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsvideotemplate.h"
#include "nvbufsurface.h"
#include "videotemplate_hip.h"

#ifndef IDENTITY_LIB
#define IDENTITY_LIB ""
#endif

#define HIP_R 0xA1
#define HIP_G 0xB2
#define HIP_B 0xC3
#define HIP_A 0xFF
#define W 32
#define H 24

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

static GstBuffer *make_device_rgba(guint w, guint h, guint8 r, guint8 g, guint8 b)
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
    if (NvBufSurfaceCreate(&s, 2, &p) != 0)
        return NULL;
    if (s->memType != NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = 2;
    if (!fill_slot_rgba(s, 0, r, g, b) || !fill_slot_rgba(s, 1, 17, 18, 19)) {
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
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, (gint)w,
                              (gint)h);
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

static GstPad *make_push_pad(void)
{
    GstPad *pad = gst_pad_new("src", GST_PAD_SRC);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static GstCaps *rgba_caps(void)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width", G_TYPE_INT,
                               W, "height", G_TYPE_INT, H, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
}

static gboolean push_preamble(GstPad *src, GstCaps *caps)
{
    GstSegment seg;

    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(src, gst_event_new_stream_start("vt0")))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static guint8 host_px(GstBuffer *buf, gint x, gint y, gint c)
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 v = 0;

    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, W, H);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 0;
    {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        if (p)
            v = p[y * stride + x * 4 + c];
    }
    gst_video_frame_unmap(&f);
    return v;
}

static int device_px(NvBufSurface *s, gint slot, gint x, gint y, gint c, guint8 *out)
{
    NvBufSurfaceParams *sp;
    guint8 *p;

    if (!s || NvBufSurfaceSyncForCpu(s, slot, -1) != 0)
        return 0;
    if (NvBufSurfaceMap(s, slot, -1, NVBUF_MAP_READ) != 0)
        return 0;
    sp = &s->surfaceList[slot];
    p = (guint8 *)sp->mappedAddr.addr[0];
    if (!p) {
        NvBufSurfaceUnMap(s, slot, -1);
        return 0;
    }
    *out = p[y * sp->planeParams.pitch[0] + x * 4 + c];
    NvBufSurfaceUnMap(s, slot, -1);
    return 1;
}

static void test_hip_fill(void)
{
    GstElement *e;
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *in, *out;
    NvBufSurface *surf;
    guint64 hits0;
    guint8 r = 0, g = 0, b = 0;

    e = gst_element_factory_make("nvdsvideotemplate", NULL);
    CHECK(e != NULL, "factory");
    if (!e)
        return;
    g_object_set(e, "customlib-name", IDENTITY_LIB, "customlib-props", "hip-fill:1", NULL);
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    caps = rgba_caps();
    CHECK(push_preamble(push, caps), "preamble");
    in = make_device_rgba(W, H, 9, 9, 9);
    CHECK(in != NULL, "CUDA_DEVICE input");
    hits0 = gst_nvdsvideotemplate_hip_hits();
    if (in)
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push device");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "HIP fill output");
    if (out) {
        CHECK(host_px(out, 2, 2, 0) == 0, "host dummy stays zero (not host fill)");
        surf = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out), nvq());
        CHECK(surf != NULL, "nvbufsurface qdata");
        for (guint slot = 0; slot < 2; slot++) {
            CHECK(device_px(surf, slot, 2, 2, 0, &r) && device_px(surf, slot, 2, 2, 1, &g) &&
                      device_px(surf, slot, 2, 2, 2, &b),
                  "map device batch slot after fill");
            CHECK(r == HIP_R && g == HIP_G && b == HIP_B, "HIP fill each device RGBA slot");
        }
        CHECK(gst_nvdsvideotemplate_hip_hits() > hits0, "HIP fill kernel used");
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
    NvBufSurfaceCreateParams p;
    NvBufSurface *probe = NULL;

    gst_init(&argc, &argv);
    if (!gst_nvdsvideotemplate_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    memset(&p, 0, sizeof(p));
    p.width = 16;
    p.height = 16;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    if (NvBufSurfaceCreate(&probe, 1, &p) != 0 || !probe ||
        probe->memType != NVBUF_MEM_CUDA_DEVICE) {
        if (probe)
            NvBufSurfaceDestroy(probe);
        printf("SKIP CUDA_DEVICE NvBufSurfaceCreate failed\n");
        return 0;
    }
    NvBufSurfaceDestroy(probe);

    CHECK(IDENTITY_LIB[0] != '\0', "IDENTITY_LIB");
    CHECK(gst_nvdsvideotemplate_register(NULL), "register");
    test_hip_fill();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsvideotemplate_gpu: all checks passed\n");
    return 0;
}
