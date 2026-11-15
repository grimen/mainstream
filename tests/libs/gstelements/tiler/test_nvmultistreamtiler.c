/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvmultistreamtiler (packet #185).
 * Derived from DS 9.1 gst-nvmultistreamtiler docs (rows/columns/width/height/
 * gpu-id/show-source/nvbuf-memory-type), nvds_parse_tiler YAML keys, and the
 * packet gate: a 2-slot NvDsBatchMeta + NvBufSurface batch composites into a
 * width×height frame with 2 tiles; slot 0 fill appears in tile 0. Host path
 * always runs. Dummy GstBuffer host pixels are zeros so a GstVideoFrame-only
 * blit cannot satisfy the probe (must peek NvBufSurface).
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvmultistreamtiler.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvds_yml_parser.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstElement *make_tiler(void)
{
    GstElement *e = gst_element_factory_make("nvmultistreamtiler", NULL);
    CHECK(e != NULL, "factory nvmultistreamtiler");
    return e;
}

static void test_factory(void)
{
    GstElement *e = make_tiler();
    if (!e)
        return;
    CHECK(g_strcmp0(G_OBJECT_TYPE_NAME(e), "GstNvMultiStreamTiler") == 0, "GType name");
    gst_object_unref(e);
}

static void test_properties_exist(void)
{
    GstElement *e = make_tiler();
    if (!e)
        return;
    static const char *names[] = {"rows",
                                  "columns",
                                  "width",
                                  "height",
                                  "gpu-id",
                                  "show-source",
                                  "nvbuf-memory-type",
                                  "compute-hw",
                                  "custom-tile-config",
                                  "square-seq-grid"};
    for (int i = 0; i < (int)G_N_ELEMENTS(names); i++) {
        GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), names[i]);
        CHECK(ps != NULL, names[i]);
    }
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_tiler();
    if (!e)
        return;
    guint rows = 0, cols = 0, width = 0, height = 0, gpu = 99;
    gint show = 0;
    gint mem = -1, compute = -1;
    gboolean square = TRUE;
    g_object_get(e, "rows", &rows, "columns", &cols, "width", &width, "height", &height, "gpu-id",
                 &gpu, "show-source", &show, "nvbuf-memory-type", &mem, "compute-hw", &compute,
                 "square-seq-grid", &square, NULL);
    CHECK(rows == 1, "rows default 1");
    CHECK(cols == 1, "columns default 1");
    CHECK(width == 1280, "width default 1280");
    CHECK(height == 720, "height default 720");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(show == -1, "show-source default -1 (composite all)");
    CHECK(mem == 0, "nvbuf-memory-type default 0");
    CHECK(compute == 0, "compute-hw default 0 (auto)");
    g_object_set(e, "compute-hw", 2, NULL);
    g_object_get(e, "compute-hw", &compute, NULL);
    CHECK(compute == 2, "compute-hw roundtrip VIC selection");
    CHECK(square == FALSE, "square-seq-grid defaults off");
    g_object_set(e, "square-seq-grid", TRUE, NULL);
    g_object_get(e, "square-seq-grid", &square, NULL);
    CHECK(square == TRUE, "square-seq-grid roundtrip");
    gst_object_unref(e);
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
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        return NvBufSurfaceSyncForDevice(s, (int)idx, -1) == 0;
    return 1;
}

/* Dummy host pixels (zeros) + NvBufSurface qdata. Tile probe must read the
 * surface slots, not the dummy GstBuffer mapping. */
static GstBuffer *make_batch_nv12(guint w, guint h, guint n, const guint8 *yvals,
                                  NvBufSurfaceMemType mem)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = mem;
    NvBufSurface *s = NULL;
    if (NvBufSurfaceCreate(&s, n, &p) != 0)
        return NULL;
    if (s->memType != mem && mem == NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = n;
    for (guint i = 0; i < n; i++) {
        if (!fill_slot_nv12(s, i, yvals[i])) {
            NvBufSurfaceDestroy(s);
            return NULL;
        }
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
    NvDsBatchMeta *bm = nvds_create_batch_meta(n);
    for (guint i = 0; i < n; i++) {
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->pad_index = i;
        fm->source_id = i;
        fm->batch_id = i;
        fm->frame_num = (gint)i;
        fm->source_frame_width = w;
        fm->source_frame_height = h;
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
    if (!gst_pad_push_event(src, gst_event_new_stream_start("tiler")))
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

static void teardown(GstPad *push, GstPad *recv, GstElement *elem, GstPad *sink, GstPad *src,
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
    if (src)
        gst_object_unref(src);
    if (caps)
        gst_caps_unref(caps);
    if (q)
        g_async_queue_unref(q);
    if (elem)
        gst_object_unref(elem);
}

static GstBuffer *run_two_slot(guint rows, guint cols, guint out_w, guint out_h, gint show,
                               guint8 y0, guint8 y1)
{
    GstElement *tiler = make_tiler();
    GstBuffer *out = NULL;
    if (!tiler)
        return NULL;
    g_object_set(tiler, "rows", rows, "columns", cols, "width", out_w, "height", out_h,
                 "show-source", show, NULL);
    GstPad *sink = gst_element_get_static_pad(tiler, "sink");
    GstPad *src = gst_element_get_static_pad(tiler, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link tiler sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link tiler src");
    CHECK(gst_element_set_state(tiler, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(32, 32);
    CHECK(push_preamble(push, caps), "preamble");
    guint8 yvals[2] = {y0, y1};
    GstBuffer *in = make_batch_nv12(32, 32, 2, yvals, NVBUF_MEM_SYSTEM);
    CHECK(in != NULL, "2-slot SYSTEM NvBufSurface batch");
    if (in)
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push batch");
    out = wait_buf(ctx.q, 2000);
    CHECK(out != NULL, "tiler emitted composited frame");
    teardown(push, recv, tiler, sink, src, caps, ctx.q);
    return out;
}

static void test_two_slot_tiles_host(void)
{
    /* 1×2 grid, 64×32 output, each tile 32×32. Slot 0 Y=80 left, slot 1 Y=160 right. */
    GstBuffer *out = run_two_slot(1, 2, 64, 32, -1, 80, 160);
    if (!out)
        return;
    guint8 t0 = y_at(out, 64, 32, 1, 1);
    guint8 t1 = y_at(out, 64, 32, 33, 1);
    CHECK(t0 == 80, "slot 0 fill appears in tile 0");
    CHECK(t1 == 160, "slot 1 fill appears in tile 1");
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
    CHECK(bm != NULL, "output keeps NvDsBatchMeta");
    gst_buffer_unref(out);
}

static void test_show_source_zooms(void)
{
    GstBuffer *out = run_two_slot(1, 2, 64, 32, 0, 90, 200);
    if (!out)
        return;
    guint8 a = y_at(out, 64, 32, 1, 1);
    guint8 b = y_at(out, 64, 32, 40, 8);
    CHECK(a == 90, "show-source=0 uses slot 0 at origin");
    CHECK(b == 90, "show-source=0 fills the whole output with slot 0");
    gst_buffer_unref(out);
}

static void test_yaml_parse_tiler(void)
{
    GstElement *e = make_tiler();
    if (!e)
        return;
    char dir[] = "/tmp/tiler-yml-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char path[256];
    snprintf(path, sizeof path, "%s/app.yml", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write yml");
    if (f) {
        fprintf(f, "tiler:\n  width: 640\n  height: 360\n  rows: 2\n  columns: 3\n  gpu-id: 0\n");
        fclose(f);
    }
    CHECK(nvds_parse_tiler(e, path, "tiler") == NVDS_YAML_PARSER_SUCCESS, "nvds_parse_tiler");
    guint w = 0, h = 0, rows = 0, cols = 0;
    g_object_get(e, "width", &w, "height", &h, "rows", &rows, "columns", &cols, NULL);
    CHECK(w == 640, "yaml width");
    CHECK(h == 360, "yaml height");
    CHECK(rows == 2, "yaml rows");
    CHECK(cols == 3, "yaml columns");
    gst_object_unref(e);
}

static GstStaticPadTemplate fixed_nvmm_src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw(memory:NVMM), format=(string)NV12, "
                    "width=(int)672, height=(int)672, framerate=(fraction)30/1"));

/* A peer that already fixed memory:NVMM must link. An unconstrained pad that
 * later sends an NVMM caps event is not the same check. */
static void test_fixed_nvmm_peer_links(void)
{
    GstElement *tiler = make_tiler();
    GstPad *sink;
    GstPad *peer;
    GstCaps *allowed;
    gchar *text;
    if (!tiler)
        return;
    sink = gst_element_get_static_pad(tiler, "sink");
    allowed = gst_pad_query_caps(sink, NULL);
    text = allowed ? gst_caps_to_string(allowed) : NULL;
    CHECK(text && strstr(text, "memory:NVMM") != NULL, "tiler sink query offers memory:NVMM");
    g_free(text);
    if (allowed)
        gst_caps_unref(allowed);
    peer = gst_pad_new_from_static_template(&fixed_nvmm_src_tmpl, "src");
    gst_pad_set_active(peer, TRUE);
    CHECK(gst_pad_link(peer, sink) == GST_PAD_LINK_OK, "fixed NVMM peer links to tiler sink");
    gst_object_unref(peer);
    gst_object_unref(sink);
    gst_object_unref(tiler);
}

/* memory:NVMM is accepted from the mux and dropped on src so plain nvdsosd still links. */
static void test_nvmm_sink_src_is_system_memory(void)
{
    GstElement *tiler = make_tiler();
    if (!tiler)
        return;
    g_object_set(tiler, "width", 32, "height", 32, NULL);
    GstPad *sink = gst_element_get_static_pad(tiler, "sink");
    GstPad *src = gst_element_get_static_pad(tiler, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link nvmm tiler sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link tiler src");
    CHECK(gst_element_set_state(tiler, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(32, 32);
    gst_caps_set_features(caps, 0, gst_caps_features_from_string("memory:NVMM"));
    CHECK(push_preamble(push, caps), "nvmm caps accepted");
    GstCaps *cur = gst_pad_get_current_caps(src);
    gchar *text = cur ? gst_caps_to_string(cur) : NULL;
    CHECK(text && strstr(text, "video/x-raw") != NULL, "tiler src is video/x-raw");
    CHECK(text && strstr(text, "memory:NVMM") == NULL, "tiler src drops memory:NVMM");
    g_free(text);
    if (cur)
        gst_caps_unref(cur);
    guint8 y = 77;
    GstBuffer *in = make_batch_nv12(32, 32, 1, &y, NVBUF_MEM_SYSTEM);
    CHECK(in != NULL, "surface-backed NVMM tiler input");
    if (in) {
        NvBufSurface *surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(in), nvq());
        GstMemory *memory =
            gst_memory_new_wrapped(0, surface, sizeof(*surface), 0, sizeof(*surface), NULL, NULL);
        CHECK(memory != NULL, "wrap NvBufSurface as NVMM input memory");
        gst_buffer_remove_all_memory(in);
        gst_buffer_append_memory(in, memory);
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "surface-sized NVMM input accepted");
        GstBuffer *out = wait_buf(ctx.q, 2000);
        CHECK(out != NULL, "surface-sized NVMM input reaches tiler output");
        if (out)
            gst_buffer_unref(out);
    }
    in = make_batch_nv12(32, 32, 1, &y, NVBUF_MEM_SYSTEM);
    CHECK(in != NULL, "raw-pixel NVMM tiler input");
    if (in) {
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "raw-pixel NVMM input accepted");
        GstBuffer *out = wait_buf(ctx.q, 2000);
        CHECK(out != NULL, "raw-pixel NVMM input reaches tiler output");
        if (out)
            gst_buffer_unref(out);
    }
    teardown(push, recv, tiler, sink, src, caps, ctx.q);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvmultistreamtiler_register(NULL), "register nvmultistreamtiler");
    test_factory();
    test_properties_exist();
    test_property_defaults();
    test_two_slot_tiles_host();
    test_fixed_nvmm_peer_links();
    test_nvmm_sink_src_is_system_memory();
    test_show_source_zooms();
    test_yaml_parse_tiler();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvmultistreamtiler: all checks passed\n");
    return 0;
}
