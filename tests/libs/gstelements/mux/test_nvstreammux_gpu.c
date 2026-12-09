/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU compose contract for nvstreammux (packet mux-hip-compose / #181).
 * Derived from MUX-CONTRACT.md §4 compose and the issue: HIP D2D into a
 * CUDA_DEVICE batch; no dest Map-memcpy; device inputs do not H2D after
 * setup. SKIP without HIP / without CUDA_DEVICE Create.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvstreammux.h"
#include "mux_blit.h"
#include "mux_hip.h"
#include "gstnvdsmeta.h"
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

static int hip_n(void)
{
#ifdef __HIP_PLATFORM_AMD__
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess)
        return 0;
    return n;
#else
    return gst_nv_mux_hip_available() ? 1 : 0;
#endif
}

static NvBufSurface *make_dev_nv12(guint w, guint h)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *s = NULL;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    if (s->memType != NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = 1;
    return s;
}

static int fill_dev_nv12(NvBufSurface *s, guint8 yval)
{
    if (!s || NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_WRITE) != 0)
        return 0;
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    guint8 *y = (guint8 *)sp->mappedAddr.addr[0];
    guint8 *uv = (guint8 *)sp->mappedAddr.addr[1];
    if (!y || !uv) {
        NvBufSurfaceUnMap(s, 0, -1);
        return 0;
    }
    for (guint row = 0; row < sp->planeParams.height[0]; row++)
        memset(y + row * sp->planeParams.pitch[0], yval, sp->planeParams.width[0]);
    for (guint row = 0; row < sp->planeParams.height[1]; row++)
        memset(uv + row * sp->planeParams.pitch[1], 128,
               sp->planeParams.width[1] * sp->planeParams.bytesPerPix[1]);
    NvBufSurfaceUnMap(s, 0, -1);
    return NvBufSurfaceSyncForDevice(s, 0, -1) == 0;
}

static int read_dev_y(NvBufSurface *s, guint index, guint8 *out)
{
    if (!s || !out || index >= s->batchSize)
        return 0;
    if (NvBufSurfaceSyncForCpu(s, (int)index, -1) != 0)
        return 0;
    if (NvBufSurfaceMap(s, (int)index, -1, NVBUF_MAP_READ) != 0) {
        NvBufSurfaceParams *sp = &s->surfaceList[index];
        int previous = 0;
        if (s->memType != NVBUF_MEM_CUDA_DEVICE || hipGetDevice(&previous) != hipSuccess ||
            hipSetDevice((int)s->gpuId) != hipSuccess ||
            NvBufSurfaceMapCudaBuffer(s, (int)index) != 0 || !sp->mappedAddr.cudaPtr)
            return 0;
        hipError_t rc = hipMemcpy(out, (guint8 *)sp->mappedAddr.cudaPtr + sp->planeParams.offset[0],
                                  1, hipMemcpyDeviceToHost);
        NvBufSurfaceUnMapCudaBuffer(s, (int)index);
        (void)hipSetDevice(previous);
        return rc == hipSuccess;
    }
    NvBufSurfaceParams *sp = &s->surfaceList[index];
    guint8 *y = (guint8 *)sp->mappedAddr.addr[0];
    if (!y) {
        NvBufSurfaceUnMap(s, (int)index, -1);
        return 0;
    }
    *out = y[0];
    NvBufSurfaceUnMap(s, (int)index, -1);
    return 1;
}

static GstBuffer *make_device_nv12_buf(guint w, guint h, guint8 yval);
static GQuark nvq(void);

static int read_dev_pixel(NvBufSurface *s, guint index, guint plane, guint x, guint y, guint8 *out,
                          guint bytes)
{
    if (!s || !out || index >= s->batchSize ||
        plane >= s->surfaceList[index].planeParams.num_planes)
        return 0;
    NvBufSurfaceParams *sp = &s->surfaceList[index];
    if (x >= sp->planeParams.width[plane] || y >= sp->planeParams.height[plane] ||
        bytes > sp->planeParams.bytesPerPix[plane])
        return 0;
    if (NvBufSurfaceSyncForCpu(s, (int)index, (int)plane) != 0 ||
        NvBufSurfaceMap(s, (int)index, (int)plane, NVBUF_MAP_READ) != 0)
        return 0;
    guint8 *data = sp->mappedAddr.addr[plane];
    if (data)
        memcpy(out,
               data + y * sp->planeParams.pitch[plane] + x * sp->planeParams.bytesPerPix[plane],
               bytes);
    NvBufSurfaceUnMap(s, (int)index, (int)plane);
    return data != NULL;
}

static void test_device_compose_padding_and_format(void)
{
    GstBuffer *in = make_device_nv12_buf(16, 8, 81);
    GstBuffer *host_rgba = NULL;
    GstBuffer *i420_input = NULL;
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *padded = NULL, *rgba = NULL, *i420 = NULL;
    p.width = p.height = 32;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    CHECK(in != NULL, "NV12 device source for padding and format conversion");
    CHECK(NvBufSurfaceCreate(&padded, 1, &p) == 0, "NV12 device padding destination");
    if (in && padded) {
        guint8 top = 0, middle = 0, uv[2] = {0};
        CHECK(gst_nv_mux_hip_compose_frame(in, NULL, padded, 0, TRUE, 0),
              "device NV12 aspect-preserving padding");
        CHECK(read_dev_pixel(padded, 0, 0, 16, 0, &top, 1) && top == 16,
              "padding band uses video black luma");
        CHECK(read_dev_pixel(padded, 0, 0, 16, 16, &middle, 1) && middle == 81,
              "padding center retains device source luma");
        CHECK(read_dev_pixel(padded, 0, 1, 8, 0, uv, 2) && uv[0] == 128 && uv[1] == 128,
              "padding band uses neutral chroma");
    }
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    CHECK(NvBufSurfaceCreate(&rgba, 1, &p) == 0, "RGBA device destination");
    if (in && rgba) {
        guint8 pixel[4] = {0};
        CHECK(gst_nv_mux_hip_compose_frame(in, NULL, rgba, 0, FALSE, 0),
              "device NV12 source converts into RGBA batch slot");
        CHECK(read_dev_pixel(rgba, 0, 0, 16, 16, pixel, 4) && pixel[0] >= 74 && pixel[0] <= 78 &&
                  pixel[1] == pixel[0] && pixel[2] == pixel[0] && pixel[3] == 255,
              "converted device RGBA pixel matches neutral NV12 source");
    }
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 16, 8);
    host_rgba = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (host_rgba) {
        GstVideoFrame vf;
        if (gst_video_frame_map(&vf, &info, host_rgba, GST_MAP_WRITE)) {
            for (guint y = 0; y < 8; y++)
                for (guint x = 0; x < 16; x++) {
                    guint8 *px = GST_VIDEO_FRAME_PLANE_DATA(&vf, 0) +
                                 y * GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0) + x * 4;
                    px[0] = 255;
                    px[1] = px[2] = 0;
                    px[3] = 255;
                }
            gst_video_frame_unmap(&vf);
        }
        guint8 yval = 0, chroma[2] = {0};
        guint64 h2d_before = gst_nv_mux_hip_h2d_count();
        CHECK(padded && gst_nv_mux_hip_compose_frame(host_rgba, &info, padded, 0, TRUE, 0),
              "host RGBA converts into padded NV12 device batch slot");
        CHECK(gst_nv_mux_hip_h2d_count() > h2d_before, "mixed host input uploads to HIP");
        CHECK(padded && read_dev_pixel(padded, 0, 0, 16, 16, &yval, 1) && yval == 82,
              "converted red center has BT.601 luma");
        CHECK(padded && read_dev_pixel(padded, 0, 1, 8, 8, chroma, 2) && chroma[0] == 90 &&
                  chroma[1] == 240,
              "converted red center has BT.601 chroma");
        p.colorFormat = NVBUF_COLOR_FORMAT_YUV420;
        CHECK(NvBufSurfaceCreate(&i420, 1, &p) == 0, "I420 device destination");
        if (i420) {
            guint8 u = 0, v = 0, pixel[4] = {0};
            CHECK(gst_nv_mux_hip_compose_frame(host_rgba, &info, i420, 0, TRUE, 0),
                  "host RGBA converts into padded I420 device batch slot");
            CHECK(read_dev_pixel(i420, 0, 1, 8, 8, &u, 1) && u == 90 &&
                      read_dev_pixel(i420, 0, 2, 8, 8, &v, 1) && v == 240,
                  "I420 batch slot stores separate chroma planes");
            i420_input = gst_buffer_new();
            if (i420_input)
                gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(i420_input), nvq(), i420, NULL);
            CHECK(i420_input && rgba &&
                      gst_nv_mux_hip_compose_frame(i420_input, NULL, rgba, 0, FALSE, 0),
                  "device I420 source converts into RGBA batch slot");
            CHECK(rgba && read_dev_pixel(rgba, 0, 0, 16, 16, pixel, 4) && pixel[0] >= 253 &&
                      pixel[1] <= 2 && pixel[2] <= 2 && pixel[3] == 255,
                  "device I420 source retains red center through HIP conversion");
        }
    }
    if (in)
        gst_buffer_unref(in);
    if (padded)
        NvBufSurfaceDestroy(padded);
    if (rgba)
        NvBufSurfaceDestroy(rgba);
    if (host_rgba)
        gst_buffer_unref(host_rgba);
    if (i420_input)
        gst_buffer_unref(i420_input);
    if (i420)
        NvBufSurfaceDestroy(i420);
}

static void test_odd_nv12_edge_chroma(void)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 5, 3);
    GstBuffer *host = gst_buffer_new_allocate(NULL, info.size, NULL);
    NvBufSurface *device = make_dev_nv12(5, 3);
    NvBufSurfaceCreateParams p = {0};
    p.width = 10;
    p.height = 6;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *dst = NULL;
    CHECK(host && device && NvBufSurfaceCreate(&dst, 1, &p) == 0,
          "odd-size NV12 source and RGBA destination");
    if (host && device && dst) {
        GstVideoFrame vf;
        gboolean mapped = gst_video_frame_map(&vf, &info, host, GST_MAP_WRITE);
        CHECK(mapped, "map odd host NV12");
        if (mapped) {
            for (guint y = 0; y < 3; y++)
                memset(GST_VIDEO_FRAME_PLANE_DATA(&vf, 0) +
                           y * GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0),
                       81, 5);
            for (guint y = 0; y < 2; y++)
                memset(GST_VIDEO_FRAME_PLANE_DATA(&vf, 1) +
                           y * GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 1),
                       128, 6);
            guint8 *last =
                GST_VIDEO_FRAME_PLANE_DATA(&vf, 1) + GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 1) + 4;
            last[0] = 255;
            gst_video_frame_unmap(&vf);
        }
        guint8 pixel[4] = {0};
        CHECK(gst_nv_mux_hip_compose_frame(host, &info, dst, 0, FALSE, 0),
              "odd host NV12 converts on HIP");
        CHECK(read_dev_pixel(dst, 0, 0, 9, 5, pixel, 4) && pixel[0] == 76 && pixel[1] == 26 &&
                  pixel[2] == 255 && pixel[3] == 255,
              "odd host NV12 reads last chroma column and row");

        mapped = NvBufSurfaceMap(device, 0, -1, NVBUF_MAP_WRITE) == 0;
        CHECK(mapped, "map odd device NV12 setup");
        NvBufSurfaceParams *sp = &device->surfaceList[0];
        if (mapped && sp->mappedAddr.addr[0] && sp->mappedAddr.addr[1]) {
            for (guint y = 0; y < 3; y++)
                memset((guint8 *)sp->mappedAddr.addr[0] + y * sp->planeParams.pitch[0], 81, 5);
            for (guint y = 0; y < 2; y++)
                memset((guint8 *)sp->mappedAddr.addr[1] + y * sp->planeParams.pitch[1], 128, 6);
            guint8 *last = (guint8 *)sp->mappedAddr.addr[1] + sp->planeParams.pitch[1] + 4;
            last[0] = 255;
        }
        if (mapped)
            NvBufSurfaceUnMap(device, 0, -1);
        CHECK(NvBufSurfaceSyncForDevice(device, 0, -1) == 0,
              "odd device NV12 setup visible to HIP");
        GstBuffer *device_input = gst_buffer_new();
        if (device_input)
            gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(device_input), nvq(), device, NULL);
        CHECK(device_input && gst_nv_mux_hip_compose_frame(device_input, NULL, dst, 0, FALSE, 0),
              "odd device NV12 converts on HIP");
        CHECK(read_dev_pixel(dst, 0, 0, 9, 5, pixel, 4) && pixel[0] == 76 && pixel[1] == 26 &&
                  pixel[2] == 255 && pixel[3] == 255,
              "odd device NV12 reads last chroma column and row");
        if (device_input)
            gst_buffer_unref(device_input);
    }
    if (host)
        gst_buffer_unref(host);
    if (device)
        NvBufSurfaceDestroy(device);
    if (dst)
        NvBufSurfaceDestroy(dst);
}

static GQuark nvq(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void surf_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

/* Dummy host pixels (left 0) + CUDA_DEVICE qdata. Host blit of the dummy
 * would yield Y=0; HIP D2D from the device surface yields yval. */
static GstBuffer *make_device_nv12_buf(guint w, guint h, guint8 yval)
{
    NvBufSurface *s = make_dev_nv12(w, h);
    if (!s)
        return NULL;
    if (!fill_dev_nv12(s, yval)) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, (gint)w, (gint)h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static void test_async_batch_single_completion(void)
{
    NvBufSurfaceCreateParams params = {0};
    params.width = 16;
    params.height = 16;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *dst = NULL;
    CHECK(NvBufSurfaceCreate(&dst, 2, &params) == 0 && dst != NULL,
          "create two-slot async batch");
    GstBuffer *first = make_device_nv12_buf(16, 16, 40);
    GstBuffer *second = make_device_nv12_buf(16, 16, 200);
    if (!dst || !first || !second) {
        CHECK(FALSE, "async batch fixtures");
        goto done;
    }
    dst->numFilled = 2;
    uint64_t completions = gst_nv_mux_hip_batch_sync_count();
    CHECK(gst_nv_mux_hip_compose_frame_async(first, NULL, dst, 0, FALSE, 0),
          "queue first device frame");
    CHECK(gst_nv_mux_hip_compose_frame_async(second, NULL, dst, 1, FALSE, 0),
          "queue second device frame");
    CHECK(gst_nv_mux_hip_batch_sync_count() == completions,
          "queueing does not synchronize per frame");
    CHECK(gst_nv_mux_hip_synchronize(dst), "complete queued batch");
    CHECK(gst_nv_mux_hip_batch_sync_count() == completions + 1,
          "two queued frames complete once");
    CHECK(NvBufSurfaceMap(dst, -1, -1, NVBUF_MAP_READ) == 0, "map completed async batch");
    for (guint i = 0; i < 2; i++) {
        NvBufSurfaceParams *sp = &dst->surfaceList[i];
        guint8 expected = i == 0 ? 40 : 200;
        CHECK(sp->mappedAddr.addr[0] && ((guint8 *)sp->mappedAddr.addr[0])[0] == expected,
              "async batch preserves per-slot pixels");
    }
    NvBufSurfaceUnMap(dst, -1, -1);
done:
    if (first)
        gst_buffer_unref(first);
    if (second)
        gst_buffer_unref(second);
    if (dst)
        NvBufSurfaceDestroy(dst);
}

/* #305: exercise the public DMA-BUF export/import contract with no host
 * GstMemory on the input. A host-frame fallback cannot preserve these pixels. */
static GstBuffer *make_imported_device_nv12_buf(guint w, guint h, guint8 yval)
{
    NvBufSurface *original = make_dev_nv12(w, h);
    NvBufSurface *imported = NULL;
    NvBufSurfaceMapParams params;
    if (!original)
        return NULL;
    if (!fill_dev_nv12(original, yval) || NvBufSurfaceGetMapParams(original, 0, &params) != 0 ||
        NvBufSurfaceImport(&imported, &params) != 0) {
        NvBufSurfaceDestroy(original);
        return NULL;
    }
    NvBufSurfaceDestroy(original);
    if (!imported || !imported->isImportedBuf || imported->memType != NVBUF_MEM_CUDA_DEVICE) {
        if (imported)
            NvBufSurfaceDestroy(imported);
        return NULL;
    }
    GstBuffer *buf = gst_buffer_new();
    if (!buf) {
        NvBufSurfaceDestroy(imported);
        return NULL;
    }
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), imported, surf_free);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static GstBuffer *make_host_rgba_buf(guint w, guint h, guint8 r, guint8 g, guint8 b)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, (gint)w, (gint)h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame vf;
    if (!buf)
        return NULL;
    if (!gst_video_frame_map(&vf, &info, buf, GST_MAP_WRITE)) {
        gst_buffer_unref(buf);
        return NULL;
    }
    for (guint y = 0; y < h; y++)
        for (guint x = 0; x < w; x++) {
            guint8 *px = GST_VIDEO_FRAME_PLANE_DATA(&vf, 0) +
                         y * GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0) + x * 4;
            px[0] = r;
            px[1] = g;
            px[2] = b;
            px[3] = 255;
        }
    gst_video_frame_unmap(&vf);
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

static GstCaps *nv12_caps(gint w, gint h)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT,
                               w, "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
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
    if (!gst_pad_push_event(src, gst_event_new_stream_start("mux-hip")))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static GstBuffer *wait_buf(GAsyncQueue *q, guint timeout_ms)
{
    return g_async_queue_timeout_pop(q, (guint64)timeout_ms * 1000);
}

static void teardown(GstPad *push, GstPad *recv, GstElement *elem, GstPad *sink, GstPad *msrc,
                     GstCaps *caps, GAsyncQueue *q)
{
    if (elem)
        gst_element_set_state(elem, GST_STATE_NULL);
    if (push) {
        gst_pad_set_active(push, FALSE);
        gst_object_unref(push);
    }
    if (recv) {
        gst_pad_set_active(recv, FALSE);
        gst_object_unref(recv);
    }
    if (sink)
        gst_object_unref(sink);
    if (msrc)
        gst_object_unref(msrc);
    if (caps)
        gst_caps_unref(caps);
    if (q)
        g_async_queue_unref(q);
    if (elem)
        gst_object_unref(elem);
}

static void test_device_inputs_d2d_no_h2d(void)
{
    printf("test device-backed HIP compose\n");
    GstElement *mux = gst_element_factory_make("nvstreammux", NULL);
    CHECK(mux != NULL, "factory nvstreammux");
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 1, "width", 64, "height", 64, "batched-push-timeout", 33000,
                 NULL);
    GstPad *sink = gst_element_request_pad_simple(mux, "sink_0");
    GstPad *msrc = gst_element_get_static_pad(mux, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink_0");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(64, 64);
    CHECK(push_preamble(push, caps), "preamble");

    GstBuffer *in0 = make_device_nv12_buf(64, 64, 99);
    GstBuffer *in1 = make_device_nv12_buf(64, 64, 77);
    CHECK(in0 != NULL && in1 != NULL, "device-backed NV12 inputs");
    if (!in0 || !in1) {
        if (in0)
            gst_buffer_unref(in0);
        if (in1)
            gst_buffer_unref(in1);
        teardown(push, recv, mux, sink, msrc, caps, ctx.q);
        return;
    }
    GstBuffer *ins[2] = {in0, in1};
    guint8 input_expect[2] = {99, 77};
    for (int i = 0; i < 2; i++) {
        guint8 y = 0;
        CHECK(read_dev_y(gst_nv_buffer_peek_surface(ins[i]), 0, &y), "read input Y");
        if (y != input_expect[i])
            fprintf(stderr, "input %d Y=%u expected=%u\n", i, y, input_expect[i]);
        CHECK(y == input_expect[i], "input device fill visible before mux");
    }

    guint64 h0 = gst_nv_mux_hip_h2d_count();
    guint64 d0 = gst_nv_mux_hip_d2h_count();
    CHECK(gst_pad_push(push, in0) == GST_FLOW_OK, "push device frame 0");
    GstBuffer *out0 = wait_buf(ctx.q, 2000);
    CHECK(out0 != NULL, "batch 0");
    CHECK(gst_pad_push(push, in1) == GST_FLOW_OK, "push device frame 1");
    GstBuffer *out1 = wait_buf(ctx.q, 2000);
    CHECK(out1 != NULL, "batch 1");
    guint64 h1 = gst_nv_mux_hip_h2d_count();
    guint64 d1 = gst_nv_mux_hip_d2h_count();
    CHECK(h1 == h0, "device inputs: H2D of those frames is 0 after setup");
    CHECK(d1 == d0, "device compose does not D2H the batch");

    GstBuffer *outs[2] = {out0, out1};
    guint8 expect[2] = {99, 77};
    for (int i = 0; i < 2; i++) {
        if (!outs[i])
            continue;
        NvBufSurface *s = gst_nv_buffer_peek_surface(outs[i]);
        CHECK(s != NULL, "batched output carries NvBufSurface");
        GstMapInfo map = GST_MAP_INFO_INIT;
        NvBufSurface *app_surface = NULL;
        if (gst_buffer_map(outs[i], &map, GST_MAP_READ)) {
            app_surface = (NvBufSurface *)map.data;
            CHECK(map.size == sizeof(NvBufSurface), "NVMM map size is NvBufSurface");
            gst_buffer_unmap(outs[i], &map);
        }
        CHECK(app_surface == s, "stock app map/cast/unmap retains the actual NvBufSurface");
        if (app_surface == s && s) {
            CHECK(app_surface->numFilled == 1 && app_surface->surfaceList == s->surfaceList,
                  "stock app surface remains usable after GstBuffer unmap");
        }
        GstBuffer *copy = gst_buffer_copy_region(outs[i], GST_BUFFER_COPY_ALL, 0, -1);
        CHECK(copy != NULL, "deep-copy device NVMM buffer");
        if (copy) {
            app_surface = NULL;
            memset(&map, 0, sizeof(map));
            if (gst_buffer_map(copy, &map, GST_MAP_READ)) {
                app_surface = (NvBufSurface *)map.data;
                CHECK(map.size == sizeof(NvBufSurface), "copied NVMM map size is NvBufSurface");
                gst_buffer_unmap(copy, &map);
            }
            CHECK(app_surface == s, "copied NVMM buffer maps the actual NvBufSurface");
            if (app_surface == s && s) {
                guint8 y = 0;
                CHECK(read_dev_y(app_surface, 0, &y) && y == expect[i],
                      "copied surface supports NvBufSurface APIs after unmap");
            }
            gst_buffer_unref(copy);
        }
        if (s) {
            CHECK(s->memType == NVBUF_MEM_CUDA_DEVICE, "batched CUDA_DEVICE output");
            CHECK(NvBufSurfaceMapCudaBuffer(s, 0) == 0, "HIP acquire dest succeeds");
            CHECK(s->surfaceList[0].mappedAddr.cudaPtr != NULL, "cudaPtr after acquire");
            NvBufSurfaceUnMapCudaBuffer(s, 0);
            guint8 y = 0;
            CHECK(read_dev_y(s, 0, &y), "read composed Y");
            if (y != expect[i])
                fprintf(stderr, "slot %d Y=%u expected=%u\n", i, y, expect[i]);
            CHECK(y == expect[i], "slot 0 matches device fill (not dummy host zeros)");
        }
        gst_buffer_unref(outs[i]);
    }

    teardown(push, recv, mux, sink, msrc, caps, ctx.q);
}

static void test_two_imported_sources_device_only(void)
{
    printf("test two imported DMA-BUF sources compose without host pixels\n");
    GstElement *mux = gst_element_factory_make("nvstreammux", NULL);
    CHECK(mux != NULL, "factory nvstreammux for imported inputs");
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 2, "width", 32, "height", 24, "batched-push-timeout", 5000000,
                 NULL);
    GstPad *sinks[2] = {gst_element_request_pad_simple(mux, "sink_0"),
                        gst_element_request_pad_simple(mux, "sink_1")};
    GstPad *pushes[2] = {make_push_pad(), make_push_pad()};
    GstPad *msrc = gst_element_get_static_pad(mux, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *recv = make_recv_pad(&ctx);
    GstCaps *caps = nv12_caps(64, 48);
    for (int i = 0; i < 2; i++)
        CHECK(sinks[i] && gst_pad_link(pushes[i], sinks[i]) == GST_PAD_LINK_OK,
              "link imported sink");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "link imported mux output");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "play imported mux");
    for (int i = 0; i < 2; i++)
        CHECK(push_preamble(pushes[i], caps), "imported source preamble");

    GstBuffer *in[2] = {make_imported_device_nv12_buf(64, 48, 81),
                        make_imported_device_nv12_buf(64, 48, 145)};
    CHECK(in[0] && in[1], "two independent imported device inputs");
    if (in[0] && in[1]) {
        guint64 h2d_before = gst_nv_mux_hip_h2d_count();
        guint64 d2h_before = gst_nv_mux_hip_d2h_count();
        guint64 sync_before = gst_nv_mux_hip_batch_sync_count();
        CHECK(gst_pad_push(pushes[0], in[0]) == GST_FLOW_OK, "push imported source 0");
        CHECK(gst_pad_push(pushes[1], in[1]) == GST_FLOW_OK, "push imported source 1");
        GstBuffer *out = wait_buf(ctx.q, 2000);
        CHECK(out != NULL, "imported batch emitted");
        CHECK(gst_nv_mux_hip_batch_sync_count() == sync_before + 1,
              "two-source mux batch completes GPU work once");
        CHECK(gst_nv_mux_hip_h2d_count() == h2d_before, "imported inputs avoid host upload");
        CHECK(gst_nv_mux_hip_d2h_count() == d2h_before, "imported batch avoids host download");
        if (out) {
            NvBufSurface *s = gst_nv_buffer_peek_surface(out);
            NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
            CHECK(s && s->memType == NVBUF_MEM_CUDA_DEVICE && s->numFilled == 2,
                  "both imported frames occupy device batch slots");
            CHECK(bm && bm->num_frames_in_batch == 2, "both imported frame metas survive");
            if (s && bm) {
                gboolean seen[2] = {FALSE, FALSE};
                for (NvDsFrameMetaList *l = bm->frame_meta_list; l; l = l->next) {
                    NvDsFrameMeta *fm = l->data;
                    CHECK(fm->source_id < 2 && fm->batch_id < 2,
                          "imported frame source and batch ids in range");
                    if (fm->source_id >= 2 || fm->batch_id >= 2)
                        continue;
                    seen[fm->source_id] = TRUE;
                    guint8 y = 0;
                    CHECK(read_dev_y(s, fm->batch_id, &y),
                          "download imported result for assertion");
                    CHECK(y == (fm->source_id == 0 ? 81 : 145),
                          "imported source pixel survives scaled device compose");
                }
                CHECK(seen[0] && seen[1], "both imported sources represented");
            }
            gst_buffer_unref(out);
        }
    }
    else {
        if (in[0])
            gst_buffer_unref(in[0]);
        if (in[1])
            gst_buffer_unref(in[1]);
    }
    gst_element_set_state(mux, GST_STATE_NULL);
    for (int i = 0; i < 2; i++) {
        if (pushes[i]) {
            gst_pad_set_active(pushes[i], FALSE);
            gst_object_unref(pushes[i]);
        }
        if (sinks[i])
            gst_object_unref(sinks[i]);
    }
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(recv);
    gst_object_unref(msrc);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_object_unref(mux);
}

static void test_two_source_mixed_format_batch(void)
{
    printf("test NV12 device and RGBA host pads in one HIP batch\n");
    GstElement *mux = gst_element_factory_make("nvstreammux", NULL);
    CHECK(mux != NULL, "mixed-format mux factory");
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 2, "width", 32, "height", 24, "batched-push-timeout", 5000000,
                 NULL);
    GstPad *sinks[2] = {gst_element_request_pad_simple(mux, "sink_0"),
                        gst_element_request_pad_simple(mux, "sink_1")};
    GstPad *pushes[2] = {make_push_pad(), make_push_pad()};
    GstPad *msrc = gst_element_get_static_pad(mux, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *recv = make_recv_pad(&ctx);
    GstCaps *caps[2] = {nv12_caps(64, 48), rgba_caps(64, 48)};
    for (int i = 0; i < 2; i++)
        CHECK(sinks[i] && gst_pad_link(pushes[i], sinks[i]) == GST_PAD_LINK_OK,
              "link mixed-format source pad");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "link mixed-format mux output");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "play mixed-format mux");
    for (int i = 0; i < 2; i++)
        CHECK(push_preamble(pushes[i], caps[i]), "mixed-format source preamble");

    GstBuffer *in[2] = {make_imported_device_nv12_buf(64, 48, 81),
                        make_host_rgba_buf(64, 48, 255, 0, 0)};
    CHECK(in[0] && in[1], "mixed-format source buffers");
    if (in[0] && in[1]) {
        guint64 h2d_before = gst_nv_mux_hip_h2d_count();
        CHECK(gst_pad_push(pushes[0], in[0]) == GST_FLOW_OK, "push device NV12 source");
        CHECK(gst_pad_push(pushes[1], in[1]) == GST_FLOW_OK, "push host RGBA source");
        GstBuffer *out = wait_buf(ctx.q, 2000);
        CHECK(out != NULL, "mixed-format batch emitted");
        CHECK(gst_nv_mux_hip_h2d_count() > h2d_before,
              "RGBA source uploaded for HIP batch conversion");
        if (out) {
            NvBufSurface *s = gst_nv_buffer_peek_surface(out);
            NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
            CHECK(s && s->memType == NVBUF_MEM_CUDA_DEVICE && s->numFilled == 2 &&
                      s->surfaceList[0].colorFormat == NVBUF_COLOR_FORMAT_NV12,
                  "mixed batch is two NV12 device slots");
            CHECK(bm && bm->num_frames_in_batch == 2, "mixed batch has both source metas");
            if (s && bm) {
                gboolean seen[2] = {FALSE, FALSE};
                for (NvDsFrameMetaList *l = bm->frame_meta_list; l; l = l->next) {
                    NvDsFrameMeta *fm = l->data;
                    CHECK(fm->source_id < 2 && fm->batch_id < 2,
                          "mixed source and batch ids in range");
                    if (fm->source_id >= 2 || fm->batch_id >= 2)
                        continue;
                    seen[fm->source_id] = TRUE;
                    guint8 y = 0, uv[2] = {0};
                    CHECK(read_dev_pixel(s, fm->batch_id, 0, 16, 12, &y, 1) &&
                              y == (fm->source_id == 0 ? 81 : 82),
                          "each mixed source occupies its correct batch slot");
                    if (fm->source_id == 1)
                        CHECK(read_dev_pixel(s, fm->batch_id, 1, 8, 6, uv, 2) && uv[0] == 90 &&
                                  uv[1] == 240,
                              "RGBA source chroma converted in HIP batch");
                }
                CHECK(seen[0] && seen[1], "both mixed sources represented");
            }
            gst_buffer_unref(out);
        }
    }
    else {
        if (in[0])
            gst_buffer_unref(in[0]);
        if (in[1])
            gst_buffer_unref(in[1]);
    }
    gst_element_set_state(mux, GST_STATE_NULL);
    for (int i = 0; i < 2; i++) {
        gst_pad_set_active(pushes[i], FALSE);
        gst_object_unref(pushes[i]);
        if (sinks[i])
            gst_object_unref(sinks[i]);
        gst_caps_unref(caps[i]);
    }
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(recv);
    gst_object_unref(msrc);
    g_async_queue_unref(ctx.q);
    gst_object_unref(mux);
}

/* A successful device compose must leave the calling HIP thread ready for
 * the next graph stage, even after an earlier recoverable HIP API error. */
static void test_device_compose_clears_stale_hip_error(void)
{
#ifdef __HIP_PLATFORM_AMD__
    GstBuffer *in = make_device_nv12_buf(320, 240, 91);
    NvBufSurfaceCreateParams p = {0};
    NvBufSurface *dst = NULL;
    CHECK(in != NULL, "device input for HIP error handoff");
    p.width = 160;
    p.height = 120;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    CHECK(NvBufSurfaceCreate(&dst, 1, &p) == 0, "device batch for HIP error handoff");
    if (in && dst) {
        (void)hipGetLastError();
        CHECK(hipMemcpy(NULL, NULL, 1, hipMemcpyDeviceToDevice) != hipSuccess,
              "seed recoverable HIP error");
        CHECK(gst_nv_mux_hip_compose_frame(in, NULL, dst, 0, TRUE, 0),
              "scaled device kernel composes after earlier HIP error");
        CHECK(hipGetLastError() == hipSuccess,
              "device compose leaves no stale HIP error for downstream kernels");
    }
    if (in)
        gst_buffer_unref(in);
    if (dst)
        NvBufSurfaceDestroy(dst);
#endif
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (hip_n() <= 0) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    NvBufSurface *probe = make_dev_nv12(16, 16);
    if (!probe) {
        printf("SKIP without HIP / without CUDA_DEVICE Create\n");
        return 0;
    }
    NvBufSurfaceDestroy(probe);
    if (!gst_nv_mux_hip_available()) {
        printf("SKIP mux HIP compose unavailable\n");
        return 0;
    }
    CHECK(gst_nvmultistream_register(NULL), "register nvstreammux");
    test_device_inputs_d2d_no_h2d();
    test_two_imported_sources_device_only();
    test_two_source_mixed_format_batch();
    test_device_compose_padding_and_format();
    test_odd_nv12_edge_chroma();
    test_async_batch_single_completion();
    test_device_compose_clears_stale_hip_error();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvstreammux_gpu: all checks passed\n");
    return 0;
}
