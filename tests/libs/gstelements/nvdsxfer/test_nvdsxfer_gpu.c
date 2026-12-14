/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU contract for nvdsxfer.
 * Fill Y=99 on gpu0 CUDA_DEVICE, xfer, HIP acquire dest, Y=99.
 * Same-device D2D always (when HIP + CUDA_DEVICE Create work).
 * Peer (gpu0 → gpu1 via hipMemcpyPeer) only if hipGetDeviceCount >= 2;
 * otherwise print a non-SKIP note so D2D still PASSes the ctest.
 * CTest SKIP_REGULAR_EXPRESSION ^SKIP is for no-HIP / no-Create only.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsxfer.h"
#include "nvbufsurface.h"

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

static GQuark nvq(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void surf_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

static int hip_n(void)
{
#ifdef __HIP_PLATFORM_AMD__
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess)
        return 0;
    return n;
#else
    return 0;
#endif
}

static int fill_slot_nv12(NvBufSurface *s, guint idx, guint8 yval)
{
    NvBufSurfaceParams *sp;
    guint8 *y, *uv;
    guint row;
    if (!s || idx >= s->batchSize)
        return 0;
    if (NvBufSurfaceMap(s, (int)idx, -1, NVBUF_MAP_WRITE) != 0)
        return 0;
    sp = &s->surfaceList[idx];
    y = (guint8 *)sp->mappedAddr.addr[0];
    uv = (guint8 *)sp->mappedAddr.addr[1];
    if (!y || !uv) {
        NvBufSurfaceUnMap(s, (int)idx, -1);
        return 0;
    }
    for (row = 0; row < sp->planeParams.height[0]; row++)
        memset(y + row * sp->planeParams.pitch[0], yval, sp->planeParams.width[0]);
    for (row = 0; row < sp->planeParams.height[1]; row++)
        memset(uv + row * sp->planeParams.pitch[1], 128,
               sp->planeParams.width[1] * sp->planeParams.bytesPerPix[1]);
    NvBufSurfaceUnMap(s, (int)idx, -1);
    return NvBufSurfaceSyncForDevice(s, (int)idx, -1) == 0;
}

static GstBuffer *make_device_nv12(guint gpu, guint w, guint h, guint8 yval)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    GstVideoInfo info;
    GstBuffer *buf;
    memset(&p, 0, sizeof(p));
    p.gpuId = gpu;
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    if (s->memType != NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = 1;
    if (!fill_slot_nv12(s, 0, yval)) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, (gint)w, (gint)h);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_buffer_memset(buf, 0, 0, info.size);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, w, h);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static int dest_y_ok(NvBufSurface *s, guint8 expect)
{
    NvBufSurfaceParams *sp;
    guint8 y00 = 0, y11 = 0;
#ifdef __HIP_PLATFORM_AMD__
    guint8 *base;
#endif
    if (!s)
        return 0;
#ifdef __HIP_PLATFORM_AMD__
    if (hipSetDevice((int)s->gpuId) != hipSuccess)
        return 0;
#endif
    if (NvBufSurfaceMapCudaBuffer(s, 0) != 0)
        return 0;
    sp = &s->surfaceList[0];
    CHECK(sp->mappedAddr.cudaPtr != NULL, "HIP acquire dest cudaPtr");
#ifdef __HIP_PLATFORM_AMD__
    base = (guint8 *)sp->mappedAddr.cudaPtr;
    if (hipMemcpy(&y00, base, 1, hipMemcpyDeviceToHost) != hipSuccess)
        y00 = 0;
    if (hipMemcpy(&y11, base + (size_t)sp->planeParams.pitch[0] + 1, 1, hipMemcpyDeviceToHost) !=
        hipSuccess)
        y11 = 0;
#else
    (void)expect;
#endif
    if (y00 != expect || y11 != expect) {
        fprintf(stderr, "dest gpu=%u Y[0,0]=%u Y[1,1]=%u want %u pitch=%u ptr=%p\n", s->gpuId, y00,
                y11, expect, sp->planeParams.pitch[0], sp->mappedAddr.cudaPtr);
        return 0;
    }
    return 1;
}

/* NV12's chroma plane is part of the public surface, even when the luma
 * plane travels through HIP. Read it independently through the surface API. */
static int dest_uv_ok(NvBufSurface *s, guint8 expect)
{
    NvBufSurfaceParams *sp;
    guint8 *uv;
    int ok;
    if (!s || NvBufSurfaceSyncForCpu(s, 0, 1) != 0 || NvBufSurfaceMap(s, 0, 1, NVBUF_MAP_READ) != 0)
        return 0;
    sp = &s->surfaceList[0];
    uv = sp->mappedAddr.addr[1];
    ok = uv && uv[0] == expect && uv[sp->planeParams.pitch[1] + 1] == expect;
    NvBufSurfaceUnMap(s, 0, 1);
    return ok;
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

static GstCaps *nv12_caps(gint w, gint h)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT,
                               w, "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
}

static gboolean push_preamble(GstPad *src, GstCaps *caps)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(src, gst_event_new_stream_start("nvdsxfer-gpu")))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static GstBuffer *run_xfer(guint dst_gpu, gint p2p, GstBuffer *in)
{
    GstElement *xfer;
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *out;

    xfer = gst_element_factory_make("nvdsxfer", NULL);
    CHECK(xfer != NULL, "factory nvdsxfer");
    if (!xfer) {
        gst_buffer_unref(in);
        return NULL;
    }
    g_object_set(xfer, "gpu-id", dst_gpu, "p2p-gpu-id", p2p, "nvbuf-memory-type", 2, NULL);
    sink = gst_element_get_static_pad(xfer, "sink");
    src = gst_element_get_static_pad(xfer, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(xfer, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    caps = nv12_caps(32, 32);
    CHECK(push_preamble(push, caps), "preamble");
    CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push device");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)4000 * 1000);
    CHECK(out != NULL, "xfer emitted");
    gst_element_set_state(xfer, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_object_unref(xfer);
    return out;
}

static void check_dest(GstBuffer *out, guint expect_gpu, guint8 expect_y, const char *tag)
{
    NvBufSurface *ds;
    char msg[128];
    if (!out)
        return;
    ds = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out), nvq());
    CHECK(ds != NULL, "dest NvBufSurface");
    if (!ds)
        return;
    CHECK(ds->memType == NVBUF_MEM_CUDA_DEVICE, "dest CUDA_DEVICE");
    snprintf(msg, sizeof msg, "%s dest gpuId", tag);
    CHECK(ds->gpuId == expect_gpu, msg);
    snprintf(msg, sizeof msg, "%s HIP acquire dest Y", tag);
    CHECK(dest_y_ok(ds, expect_y), msg);
    snprintf(msg, sizeof msg, "%s dest NV12 UV", tag);
    CHECK(dest_uv_ok(ds, 128), msg);
}

static void test_same_gpu_d2d(void)
{
    GstBuffer *in, *out;
    guint64 d2d0;
    printf("test same-gpu D2D Y=99\n");
    in = make_device_nv12(0, 32, 32, 99);
    CHECK(in != NULL, "gpu0 CUDA_DEVICE Y=99");
    if (!in)
        return;
    d2d0 = gst_nv_xfer_d2d_count();
    out = run_xfer(0, -1, in);
    check_dest(out, 0, 99, "d2d");
    CHECK(gst_nv_xfer_d2d_count() > d2d0, "same-gpu used hipMemcpy D2D");
    if (out)
        gst_buffer_unref(out);
}

static void test_peer(void)
{
    GstBuffer *in, *out, *probe;
    guint64 peer0;
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;

    printf("test peer gpu0 -> gpu1 Y=99\n");
    memset(&p, 0, sizeof(p));
    p.gpuId = 1;
    p.width = 32;
    p.height = 32;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0 || !s || s->memType != NVBUF_MEM_CUDA_DEVICE) {
        if (s)
            NvBufSurfaceDestroy(s);
        printf("peer: dest gpu1 CUDA_DEVICE Create failed (not a ctest SKIP)\n");
        return;
    }
    NvBufSurfaceDestroy(s);

    in = make_device_nv12(0, 32, 32, 99);
    CHECK(in != NULL, "gpu0 CUDA_DEVICE Y=99 for peer");
    if (!in)
        return;
    peer0 = gst_nv_xfer_peer_count();
    out = run_xfer(1, 0, in);
    check_dest(out, 1, 99, "peer");
    CHECK(gst_nv_xfer_peer_count() > peer0, "peer used hipMemcpyPeer");
    if (out) {
        probe = out;
        gst_buffer_unref(probe);
    }
}

static void test_no_format_conversion(void)
{
    GstBuffer *in = make_device_nv12(0, 32, 32, 77);
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *dst = NULL;
    NvBufSurface *src;
    CHECK(in != NULL, "NV12 input for no-conversion contract");
    if (!in)
        return;
    src = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(in), nvq());
    p.gpuId = 0;
    p.width = 32;
    p.height = 32;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    CHECK(NvBufSurfaceCreate(&dst, 1, &p) == 0 && dst,
          "RGBA destination for no-conversion contract");
    if (dst) {
        CHECK(!gst_nv_xfer_copy_surface(src, dst, -1),
              "nvdsxfer rejects NV12-to-RGBA surface copy");
        NvBufSurfaceDestroy(dst);
    }
    gst_buffer_unref(in);
}

static void test_device_host_and_pitch_paths(void)
{
    /* Exercise CUDA_DEVICE -> SYSTEM (hip_copy_to_host), SYSTEM -> CUDA_DEVICE
     * (hip_copy_from_host), mismatched-pitch row-by-row copy, and error paths. */
    NvBufSurfaceCreateParams dp = {0}, hp = {0};
    NvBufSurface *dev = NULL, *sys = NULL, *dev2 = NULL;
    dp.gpuId = 0;
    dp.width = 48;
    dp.height = 32;
    dp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    dp.layout = NVBUF_LAYOUT_PITCH;
    dp.memType = NVBUF_MEM_CUDA_DEVICE;
    hp = dp;
    hp.memType = NVBUF_MEM_SYSTEM;

    CHECK(NvBufSurfaceCreate(&dev, 1, &dp) == 0 && dev, "alloc dev NV12");
    CHECK(NvBufSurfaceCreate(&sys, 1, &hp) == 0 && sys, "alloc sys NV12");
    CHECK(NvBufSurfaceCreate(&dev2, 1, &dp) == 0 && dev2, "alloc dev2 NV12");
    if (dev && sys && dev2) {
        sys->numFilled = 1;
        dev->numFilled = 1;
        dev2->numFilled = 1;

        /* Fill SYSTEM surface with Y=123, UV=140. */
        CHECK(NvBufSurfaceMap(sys, 0, -1, NVBUF_MAP_WRITE) == 0, "map sys write");
        {
            NvBufSurfaceParams *sp = &sys->surfaceList[0];
            uint8_t *y0 = (uint8_t *)sp->mappedAddr.addr[0];
            uint8_t *uv0 = (uint8_t *)sp->mappedAddr.addr[1];
            for (uint32_t r = 0; r < sp->planeParams.height[0]; r++)
                memset(y0 + (size_t)r * sp->planeParams.pitch[0], 123, sp->planeParams.width[0]);
            for (uint32_t r = 0; r < sp->planeParams.height[1]; r++)
                memset(uv0 + (size_t)r * sp->planeParams.pitch[1], 140,
                       sp->planeParams.width[1] * 2);
        }
        NvBufSurfaceUnMap(sys, 0, -1);

        /* SYSTEM -> CUDA_DEVICE (hip_copy_from_host). */
        CHECK(gst_nv_xfer_copy_surface(sys, dev, -1), "SYSTEM -> CUDA_DEVICE copy");
        CHECK(dest_y_ok(dev, 123), "SYSTEM -> CUDA_DEVICE Y=123");
        CHECK(dest_uv_ok(dev, 140), "SYSTEM -> CUDA_DEVICE UV=140");

        /* CUDA_DEVICE -> SYSTEM (hip_copy_to_host). */
        CHECK(NvBufSurfaceMap(sys, 0, -1, NVBUF_MAP_WRITE) == 0, "clear sys");
        memset(sys->surfaceList[0].mappedAddr.addr[0], 0, sys->surfaceList[0].planeParams.psize[0]);
        memset(sys->surfaceList[0].mappedAddr.addr[1], 0, sys->surfaceList[0].planeParams.psize[1]);
        NvBufSurfaceUnMap(sys, 0, -1);
        CHECK(gst_nv_xfer_copy_surface(dev, sys, -1), "CUDA_DEVICE -> SYSTEM copy");
        CHECK(NvBufSurfaceMap(sys, 0, -1, NVBUF_MAP_READ) == 0, "map sys verify");
        CHECK(((uint8_t *)sys->surfaceList[0].mappedAddr.addr[0])[0] == 123,
              "CUDA_DEVICE -> SYSTEM Y=123");
        CHECK(((uint8_t *)sys->surfaceList[0].mappedAddr.addr[1])[0] == 140,
              "CUDA_DEVICE -> SYSTEM UV=140");
        NvBufSurfaceUnMap(sys, 0, -1);

        /* Row-by-row D2D copy when src and dst pitches differ. */
        if (dev->surfaceList[0].planeParams.pitch[0] == dev2->surfaceList[0].planeParams.pitch[0]) {
            /* Create a contiguous linear HIP surface with tighter pitch (48 vs VA 256). */
            NvBufSurface *lin = NULL;
            NvBufSurfaceCreateParams lp = dp;
            lp.isContiguous = 1;
            if (NvBufSurfaceCreate(&lin, 1, &lp) == 0 && lin) {
                lin->numFilled = 1;
                CHECK(gst_nv_xfer_copy_surface(dev, lin, -1), "VA -> contiguous HIP D2D copy");
                CHECK(gst_nv_xfer_copy_surface(lin, dev2, -1), "contiguous HIP -> VA D2D copy");
                CHECK(dest_y_ok(dev2, 123), "mismatched-pitch D2D round-trip Y=123");
                /* Also test mismatched-pitch SYSTEM <-> contiguous HIP. */
                CHECK(gst_nv_xfer_copy_surface(sys, lin, -1), "SYSTEM -> contiguous HIP");
                CHECK(gst_nv_xfer_copy_surface(lin, sys, -1), "contiguous HIP -> SYSTEM");
                NvBufSurfaceDestroy(lin);
            }
        }

        /* Explicit P2P with unreachable destination gpuId must fail closed (no host fallback). */
        uint32_t saved_gpu = dev2->gpuId;
        dev2->gpuId = 99;
        CHECK(!gst_nv_xfer_copy_surface(dev, dev2, 0),
              "explicit p2p with invalid dst gpuId fails closed");
        dev2->gpuId = saved_gpu;
    }
    if (dev)
        NvBufSurfaceDestroy(dev);
    if (sys)
        NvBufSurfaceDestroy(sys);
    if (dev2)
        NvBufSurfaceDestroy(dev2);
}

int main(int argc, char **argv)
{
    GstBuffer *probe;
    gst_init(&argc, &argv);
    if (!gst_nv_xfer_hip_available() || hip_n() < 1) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(gst_nvdsxfer_register(NULL), "register");
    probe = make_device_nv12(0, 32, 32, 1);
    if (!probe) {
        printf("SKIP CUDA_DEVICE NvBufSurfaceCreate failed\n");
        return 0;
    }
    gst_buffer_unref(probe);
    test_same_gpu_d2d();
    test_no_format_conversion();
    test_device_host_and_pitch_paths();
    if (hip_n() < 2)
        printf("peer: only one HIP device (D2D still required)\n");
    else
        test_peer();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsxfer_gpu: all checks passed\n");
    return 0;
}
