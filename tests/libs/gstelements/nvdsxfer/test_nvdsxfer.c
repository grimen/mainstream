/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdsxfer (issue #213).
 *
 * Derived from the public DS 9.1 gst-nvdsxfer table
 * (https://docs.nvidia.com/metropolis/deepstream/9.1/text/DS_plugin_gst-nvdsxfer.html)
 * BEFORE implementation: factory nvdsxfer, GstBaseTransform, properties
 * gpu-id (dest), p2p-gpu-id (src / P2P), batch-size, buffer-pool-size,
 * nvbuf-memory-type. Host SYSTEM NvBufSurface Y=99 survives xfer.
 * GPU peer / D2D lives in test_nvdsxfer_gpu.c.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsxfer.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static const char *k_props[] = {"gpu-id", "p2p-gpu-id", "batch-size", "buffer-pool-size",
                                "nvbuf-memory-type"};

static GQuark nvq(void)
{
    return g_quark_from_static_string("nvbufsurface");
}

static void surf_free(gpointer p)
{
    if (p)
        NvBufSurfaceDestroy((NvBufSurface *)p);
}

static GstElement *make_xfer(void)
{
    GstElement *e = gst_element_factory_make("nvdsxfer", NULL);
    CHECK(e != NULL, "factory nvdsxfer");
    return e;
}

static void test_factory_rank_pads(void)
{
    GstElement *e = make_xfer();
    GstElementFactory *f;
    GstPad *sink, *src;
    if (!e)
        return;
    CHECK(GST_IS_BASE_TRANSFORM(e), "nvdsxfer is GstBaseTransform");
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    CHECK(sink != NULL, "sink pad");
    CHECK(src != NULL, "src pad");
    if (sink)
        gst_object_unref(sink);
    if (src)
        gst_object_unref(src);
    f = gst_element_get_factory(e);
    CHECK(f && gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
          "nvdsxfer rank PRIMARY");
    gst_object_unref(e);
}

static void test_ds_property_names(void)
{
    GstElement *e = make_xfer();
    size_t i;
    if (!e)
        return;
    for (i = 0; i < G_N_ELEMENTS(k_props); i++) {
        GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), k_props[i]);
        CHECK(ps != NULL, k_props[i]);
    }
    gst_object_unref(e);
}

static void test_property_defaults_and_roundtrip(void)
{
    GstElement *e = make_xfer();
    guint gpu = 99, batch = 99, pool = 99;
    gint p2p = 0, mem = -1;
    if (!e)
        return;
    g_object_get(e, "gpu-id", &gpu, "p2p-gpu-id", &p2p, "batch-size", &batch, "buffer-pool-size",
                 &pool, "nvbuf-memory-type", &mem, NULL);
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(p2p == -1, "p2p-gpu-id default -1 (P2P off)");
    CHECK(batch == 1, "batch-size default 1");
    CHECK(pool == 4, "buffer-pool-size default 4");
    CHECK(mem == 0, "nvbuf-memory-type default 0");
    g_object_set(e, "gpu-id", 1u, "p2p-gpu-id", 0, "batch-size", 2u, "buffer-pool-size", 8u,
                 "nvbuf-memory-type", 2, NULL);
    gpu = 0;
    p2p = -2;
    batch = 0;
    pool = 0;
    mem = -1;
    g_object_get(e, "gpu-id", &gpu, "p2p-gpu-id", &p2p, "batch-size", &batch, "buffer-pool-size",
                 &pool, "nvbuf-memory-type", &mem, NULL);
    CHECK(gpu == 1, "gpu-id set 1");
    CHECK(p2p == 0, "p2p-gpu-id set 0");
    CHECK(batch == 2, "batch-size set 2");
    CHECK(pool == 8, "buffer-pool-size set 8");
    CHECK(mem == 2, "nvbuf-memory-type set 2 (cuda-device)");
    gst_object_unref(e);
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
    return 1;
}

static guint8 y_from_surface(NvBufSurface *s, guint idx, guint x, guint y)
{
    NvBufSurfaceParams *sp;
    guint8 *p;
    guint8 v = 0;
    if (!s || idx >= s->batchSize)
        return 0;
    if (NvBufSurfaceMap(s, (int)idx, -1, NVBUF_MAP_READ) != 0)
        return 0;
    sp = &s->surfaceList[idx];
    p = (guint8 *)sp->mappedAddr.addr[0];
    if (p && x < sp->planeParams.width[0] && y < sp->planeParams.height[0])
        v = p[y * sp->planeParams.pitch[0] + x];
    NvBufSurfaceUnMap(s, (int)idx, -1);
    return v;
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
    if (!gst_pad_push_event(src, gst_event_new_stream_start("nvdsxfer-host")))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static GstBuffer *make_system_nv12(guint w, guint h, guint8 yval)
{
    NvBufSurfaceCreateParams p;
    NvBufSurface *s = NULL;
    GstVideoInfo info;
    GstBuffer *buf;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    /* Capacity may exceed numFilled; only the two live slots travel. */
    if (NvBufSurfaceCreate(&s, 3, &p) != 0)
        return NULL;
    s->numFilled = 2;
    if (!fill_slot_nv12(s, 0, yval) || !fill_slot_nv12(s, 1, 51)) {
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
    {
        NvDsBatchMeta *bm = nvds_create_batch_meta(2);
        for (guint i = 0; i < 2; i++) {
            NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
            fm->source_id = i == 0 ? 11 : 22;
            fm->batch_id = i;
            fm->frame_num = i + 7;
            nvds_add_frame_meta_to_batch(bm, fm);
        }
        gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
    }
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static void test_host_system_y99(void)
{
    GstElement *xfer;
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *in, *out;
    NvBufSurface *ds;

    printf("test host SYSTEM Y=99 xfer\n");
    xfer = make_xfer();
    if (!xfer)
        return;
    g_object_set(xfer, "gpu-id", 0u, "p2p-gpu-id", -1, "batch-size", 2u, NULL);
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
    in = make_system_nv12(32, 32, 99);
    CHECK(in != NULL, "SYSTEM NV12 Y=99");
    if (in)
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "xfer emitted");
    if (out) {
        ds = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out), nvq());
        CHECK(ds != NULL, "output carries NvBufSurface");
        if (ds) {
            CHECK(ds->numFilled == 2, "two filled surface slots preserved");
            CHECK(y_from_surface(ds, 0, 1, 1) == 99, "dest Y=99");
            CHECK(y_from_surface(ds, 1, 1, 1) == 51, "second slot Y=51");
        }
        {
            NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
            CHECK(bm && bm->num_frames_in_batch == 2, "two frame metadata records preserved");
            if (bm && bm->frame_meta_list && bm->frame_meta_list->next) {
                NvDsFrameMeta *f0 = bm->frame_meta_list->data;
                NvDsFrameMeta *f1 = bm->frame_meta_list->next->data;
                CHECK(f0->source_id == 11 && f1->source_id == 22,
                      "frame source IDs preserved in order");
            }
        }
        gst_buffer_unref(out);
    }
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
}

static void test_filled_slots_not_capacity(void)
{
    GstBuffer *in = make_system_nv12(32, 32, 99);
    NvBufSurface *src;
    NvBufSurface *dst = NULL;
    NvBufSurfaceCreateParams p = {0};
    CHECK(in != NULL, "three-slot capacity with two filled slots");
    if (!in)
        return;
    src = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(in), nvq());
    p.width = 32;
    p.height = 32;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    CHECK(NvBufSurfaceCreate(&dst, 2, &p) == 0 && dst,
          "two-slot destination for filled-count contract");
    if (dst) {
        CHECK(gst_nv_xfer_copy_surface(src, dst, -1),
              "copy only numFilled slots regardless of source capacity");
        CHECK(dst->numFilled == 2 && y_from_surface(dst, 0, 1, 1) == 99 &&
                  y_from_surface(dst, 1, 1, 1) == 51,
              "both filled slots preserved");
        NvBufSurfaceDestroy(dst);
    }
    gst_buffer_unref(in);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdsxfer_register(NULL), "register nvdsxfer");
    test_factory_rank_pads();
    test_ds_property_names();
    test_property_defaults_and_roundtrip();
    test_host_system_y99();
    test_filled_slots_not_capacity();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsxfer: all checks passed\n");
    return 0;
}
