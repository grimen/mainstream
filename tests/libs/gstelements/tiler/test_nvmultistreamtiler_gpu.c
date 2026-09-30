/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU compose contract for nvmultistreamtiler (#185).
 * HIP D2D when the input NvBufSurface is CUDA_DEVICE. Dummy host pixels are
 * zeros, so a host GstVideoFrame blit cannot match the device fill. SKIP
 * without HIP / without CUDA_DEVICE Create. CTest SKIP_REGULAR_EXPRESSION ^SKIP.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvmultistreamtiler.h"
#include "tiler_blit.h"
#include "tiler_hip.h"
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

static GQuark nvq(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void surf_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

static int fill_slot_nv12(NvBufSurface *s, guint idx, guint8 yval)
{
    if (!s || idx >= s->batchSize)
        return 0;
    if (NvBufSurfaceMap(s, (int)idx, -1, NVBUF_MAP_WRITE) != 0)
        return 0;
    NvBufSurfaceParams *sp = &s->surfaceList[idx];
    guint8 *y = (guint8 *)sp->mappedAddr.addr[0];
    guint8 *uv = (guint8 *)sp->mappedAddr.addr[1];
    if (!y || !uv) {
        NvBufSurfaceUnMap(s, (int)idx, -1);
        return 0;
    }
    for (guint row = 0; row < sp->planeParams.height[0]; row++)
        memset(y + row * sp->planeParams.pitch[0], yval, sp->planeParams.width[0]);
    for (guint row = 0; row < sp->planeParams.height[1]; row++)
        memset(uv + row * sp->planeParams.pitch[1], 128,
               sp->planeParams.width[1] * sp->planeParams.bytesPerPix[1]);
    NvBufSurfaceUnMap(s, (int)idx, -1);
    return NvBufSurfaceSyncForDevice(s, (int)idx, -1) == 0;
}

static GstBuffer *make_device_batch(guint w, guint h, guint8 y0, guint8 y1)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *s = NULL;
    if (NvBufSurfaceCreate(&s, 2, &p) != 0)
        return NULL;
    if (s->memType != NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = 2;
    if (!fill_slot_nv12(s, 0, y0) || !fill_slot_nv12(s, 1, y1)) {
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
    gst_buffer_memset(buf, 0, 0, info.size);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, w, h);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    NvDsBatchMeta *bm = nvds_create_batch_meta(2);
    for (guint i = 0; i < 2; i++) {
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->pad_index = i;
        fm->source_id = i;
        fm->batch_id = i;
        fm->pipeline_width = w;
        fm->pipeline_height = h;
        nvds_add_frame_meta_to_batch(bm, fm);
    }
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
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

static gboolean push_preamble(GstPad *src, GstCaps *caps)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(src, gst_event_new_stream_start("tiler-hip")))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static guint8 y_at(GstBuffer *buf, gint w, gint h, gint x, gint y)
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 v = 0;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, w, h);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 0;
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
    gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
    if (p && x >= 0 && y >= 0 && x < w && y < h)
        v = p[y * stride + x];
    gst_video_frame_unmap(&f);
    return v;
}

static void test_device_batch_d2d(void)
{
    printf("test CUDA_DEVICE HIP D2D tiles\n");
    GstElement *tiler = gst_element_factory_make("nvmultistreamtiler", NULL);
    CHECK(tiler != NULL, "factory nvmultistreamtiler");
    if (!tiler)
        return;
    g_object_set(tiler, "rows", 1, "columns", 2, "width", 64, "height", 32, NULL);
    GstPad *sink = gst_element_get_static_pad(tiler, "sink");
    GstPad *src = gst_element_get_static_pad(tiler, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(tiler, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(32, 32);
    CHECK(push_preamble(push, caps), "preamble");

    GstBuffer *in = make_device_batch(32, 32, 99, 44);
    CHECK(in != NULL, "CUDA_DEVICE 2-slot batch");
    guint64 h2d0 = gst_nv_tiler_hip_h2d_count();
    guint64 d2d0 = gst_nv_tiler_hip_d2d_count();
    if (in)
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push device batch");
    GstBuffer *out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "tiler emitted");
    if (out) {
        guint8 t0 = y_at(out, 64, 32, 1, 1);
        guint8 t1 = y_at(out, 64, 32, 33, 1);
        CHECK(t0 == 99, "HIP: slot 0 fill in tile 0");
        CHECK(t1 == 44, "HIP: slot 1 fill in tile 1");
        CHECK(gst_nv_tiler_hip_d2d_count() > d2d0, "HIP D2D tile path used");
        CHECK(gst_nv_tiler_hip_h2d_count() == h2d0, "device input does not H2D");
        gst_buffer_unref(out);
    }
    gst_element_set_state(tiler, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_object_unref(tiler);
}

/* expect_d2d: 1 if the HIP D2D counter must rise, 0 if it must stay put.
 * expect_cuda_out: 1 CUDA_DEVICE output surface, 0 must not carry one, -1 skip.
 */
static void push_device_grid(const char *label, guint compute_hw, gint mem_type, int expect_d2d,
                             int expect_cuda_out)
{
    char msg[192];
    printf("test %s\n", label);
    GstElement *tiler = gst_element_factory_make("nvmultistreamtiler", NULL);
    snprintf(msg, sizeof msg, "%s: factory", label);
    CHECK(tiler != NULL, msg);
    if (!tiler)
        return;
    g_object_set(tiler, "rows", 1, "columns", 2, "width", 64, "height", 32, "compute-hw",
                 compute_hw, "nvbuf-memory-type", mem_type, NULL);
    GstPad *sink = gst_element_get_static_pad(tiler, "sink");
    GstPad *src = gst_element_get_static_pad(tiler, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    snprintf(msg, sizeof msg, "%s: link sink", label);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, msg);
    snprintf(msg, sizeof msg, "%s: link src", label);
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, msg);
    snprintf(msg, sizeof msg, "%s: playing", label);
    CHECK(gst_element_set_state(tiler, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, msg);
    GstCaps *caps = nv12_caps(32, 32);
    snprintf(msg, sizeof msg, "%s: preamble", label);
    CHECK(push_preamble(push, caps), msg);

    GstBuffer *in = make_device_batch(32, 32, 99, 44);
    snprintf(msg, sizeof msg, "%s: CUDA_DEVICE 2-slot batch", label);
    CHECK(in != NULL, msg);
    guint64 d2d0 = gst_nv_tiler_hip_d2d_count();
    if (in) {
        snprintf(msg, sizeof msg, "%s: push device batch", label);
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, msg);
    }
    GstBuffer *out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    snprintf(msg, sizeof msg, "%s: tiler emitted", label);
    CHECK(out != NULL, msg);
    if (out) {
        guint8 t0 = y_at(out, 64, 32, 1, 1);
        guint8 t1 = y_at(out, 64, 32, 33, 1);
        snprintf(msg, sizeof msg, "%s: slot 0 fill in tile 0", label);
        CHECK(t0 == 99, msg);
        snprintf(msg, sizeof msg, "%s: slot 1 fill in tile 1", label);
        CHECK(t1 == 44, msg);
        if (expect_d2d) {
            snprintf(msg, sizeof msg, "%s: HIP D2D tile path used", label);
            CHECK(gst_nv_tiler_hip_d2d_count() > d2d0, msg);
        }
        else {
            snprintf(msg, sizeof msg, "%s: HIP D2D count unchanged", label);
            CHECK(gst_nv_tiler_hip_d2d_count() == d2d0, msg);
        }
        if (expect_cuda_out >= 0) {
            NvBufSurface *os = gst_nv_tiler_peek_surface(out);
            if (expect_cuda_out) {
                snprintf(msg, sizeof msg, "%s: output carries CUDA_DEVICE NvBufSurface", label);
                CHECK(os && os->memType == NVBUF_MEM_CUDA_DEVICE, msg);
            }
            else {
                snprintf(msg, sizeof msg, "%s: output is not a CUDA_DEVICE NvBufSurface", label);
                CHECK(!os || os->memType != NVBUF_MEM_CUDA_DEVICE, msg);
            }
        }
        gst_buffer_unref(out);
    }
    gst_element_set_state(tiler, GST_STATE_NULL);
    gst_pad_set_active(push, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push);
    gst_object_unref(recv);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_object_unref(tiler);
}

static void test_compute_hw_and_memory_type(void)
{
    /* VIC: no hardware path on this box. Host grid, D2D counter stays put. */
    push_device_grid("compute-hw=2 host blit", 2, 0, 0, 0);
    /* auto + pinned: host blit, no CUDA_DEVICE output surface. */
    push_device_grid("nvbuf-memory-type=1 compute-hw=0", 0, 1, 0, 0);
    /* auto + cuda-device: today's HIP D2D attach. */
    push_device_grid("nvbuf-memory-type=2 compute-hw=0", 0, 2, 1, 1);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!gst_nv_tiler_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    CHECK(gst_nvmultistreamtiler_register(NULL), "register");
    GstBuffer *probe = make_device_batch(32, 32, 1, 2);
    if (!probe) {
        printf("SKIP CUDA_DEVICE NvBufSurfaceCreate failed\n");
        return 0;
    }
    gst_buffer_unref(probe);
    test_device_batch_d2d();
    test_compute_hw_and_memory_type();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvmultistreamtiler_gpu: all checks passed\n");
    return 0;
}
