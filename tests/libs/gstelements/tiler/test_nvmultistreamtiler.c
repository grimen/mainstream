/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvmultistreamtiler.
 * Derived from DS 9.1 gst-nvmultistreamtiler docs (rows/columns/width/height/
 * gpu-id/show-source/nvbuf-memory-type), nvds_parse_tiler YAML keys, and the
 * packet gate: a 2-slot NvDsBatchMeta + NvBufSurface batch composites into a
 * width×height frame with 2 tiles; slot 0 fill appears in tile 0. Host path
 * always runs. Dummy GstBuffer host pixels are zeros so a GstVideoFrame-only
 * blit cannot satisfy the probe (must peek NvBufSurface).
 */
#include <math.h>
#include <stdint.h>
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

/* A system-memory consumer: the tiler offers memory:NVMM first, so a pad
 * without a template would receive memory:NVMM. */
static GstStaticPadTemplate sys_only_sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-raw"));

static GstPad *make_recv_pad(RecvCtx *ctx)
{
    GstPad *pad = gst_pad_new_from_static_template(&sys_only_sink_tmpl, "sink");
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

/* memory:NVMM is accepted from the mux, and a system-memory peer still links
 * and gets system memory. */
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

static GstStaticPadTemplate nvmm_only_sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw(memory:NVMM), format=(string){ NV12, RGBA }"));

/* Same order as nvdsosd's sink template: memory:NVMM first, then system memory. */
static GstStaticPadTemplate nvmm_first_sink_tmpl = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw(memory:NVMM), format=(string){ NV12, RGBA }; "
                    "video/x-raw, format=(string){ NV12, RGBA }"));

static GstPad *make_recv_pad_tmpl(RecvCtx *ctx, GstStaticPadTemplate *tmpl)
{
    GstPad *pad = gst_pad_new_from_static_template(tmpl, "sink");
    gst_pad_set_element_private(pad, ctx);
    gst_pad_set_chain_function(pad, recv_chain);
    gst_pad_set_event_function(pad, recv_event);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static gboolean src_caps_nvmm(GstPad *src)
{
    GstCaps *cur = gst_pad_get_current_caps(src);
    gboolean nvmm = FALSE;
    if (cur) {
        GstCapsFeatures *f = gst_caps_get_features(cur, 0);
        nvmm = f && gst_caps_features_contains(f, "memory:NVMM");
        gst_caps_unref(cur);
    }
    return nvmm;
}

/* The DeepStream tiler's output is an NVMM surface. A peer that accepts only
 * memory:NVMM links and receives the composited frame, whatever memory the
 * input uses. Without a device the frame is host-blitted into the buffer, as
 * the CPU streammux sends NVMM. */
static void test_nvmm_only_peer_gets_nvmm(void)
{
    for (int nvmm_in = 1; nvmm_in >= 0; nvmm_in--) {
        GstElement *tiler = make_tiler();
        if (!tiler)
            return;
        g_object_set(tiler, "rows", 1, "columns", 2, "width", 64, "height", 32, NULL);
        GstPad *sink = gst_element_get_static_pad(tiler, "sink");
        GstPad *src = gst_element_get_static_pad(tiler, "src");
        RecvCtx ctx = {.q = g_async_queue_new()};
        GstPad *push = make_push_pad();
        GstPad *recv = make_recv_pad_tmpl(&ctx, &nvmm_only_sink_tmpl);
        CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link tiler sink");
        CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "NVMM-only peer links to the tiler src");
        CHECK(gst_element_set_state(tiler, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
              "playing");
        GstCaps *caps = nv12_caps(32, 32);
        if (nvmm_in)
            gst_caps_set_features(caps, 0, gst_caps_features_from_string("memory:NVMM"));
        CHECK(push_preamble(push, caps),
              nvmm_in ? "NVMM input caps accepted" : "system-memory input caps accepted");
        guint8 yvals[2] = {70, 140};
        GstBuffer *in = make_batch_nv12(32, 32, 2, yvals, NVBUF_MEM_SYSTEM);
        CHECK(in && gst_pad_push(push, in) == GST_FLOW_OK, "push batch to an NVMM-only peer");
        CHECK(src_caps_nvmm(src), "tiler src negotiated memory:NVMM");
        GstBuffer *out = wait_buf(ctx.q, 2000);
        CHECK(out != NULL, "NVMM-only peer receives the frame");
        if (out) {
            CHECK(y_at(out, 64, 32, 1, 1) == 70 && y_at(out, 64, 32, 33, 1) == 140,
                  "host-composited tiles under memory:NVMM caps");
            gst_buffer_unref(out);
        }
        teardown(push, recv, tiler, sink, src, caps, ctx.q);
    }
}

/* A device batch gives an NVMM peer a buffer that maps to the composed
 * one-frame NvBufSurface. Without a GPU both surfaces are host memory, which
 * MAINSTREAM_CPU_NVMM_ALIAS=1 opts into. */
static void check_nvmm_descriptor_from_device_batch(guint compute_hw)
{
    g_setenv("MAINSTREAM_CPU_NVMM_ALIAS", "1", TRUE);
    GstElement *tiler = make_tiler();
    if (!tiler)
        return;
    g_object_set(tiler, "rows", 1, "columns", 2, "width", 64, "height", 32, "compute-hw",
                 compute_hw, NULL);
    GstPad *sink = gst_element_get_static_pad(tiler, "sink");
    GstPad *src = gst_element_get_static_pad(tiler, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad_tmpl(&ctx, &nvmm_only_sink_tmpl);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link tiler sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link the NVMM peer");
    CHECK(gst_element_set_state(tiler, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(32, 32);
    gst_caps_set_features(caps, 0, gst_caps_features_from_string("memory:NVMM"));
    CHECK(push_preamble(push, caps), "preamble");
    guint8 yvals[2] = {70, 140};
    GstBuffer *in = make_batch_nv12(32, 32, 2, yvals, NVBUF_MEM_CUDA_DEVICE);
    CHECK(in && gst_pad_push(push, in) == GST_FLOW_OK, "push a device batch");
    GstBuffer *out = wait_buf(ctx.q, 2000);
    GstMapInfo map = GST_MAP_INFO_INIT;
    CHECK(out && gst_buffer_map(out, &map, GST_MAP_READ), "map the NVMM output");
    CHECK(map.size == sizeof(NvBufSurface), "NVMM output maps to a surface descriptor");
    if (map.size == sizeof(NvBufSurface)) {
        NvBufSurface *s = (NvBufSurface *)map.data;
        CHECK(s->numFilled == 1 && s->surfaceList[0].width == 64 && s->surfaceList[0].height == 32,
              "one composed frame of the output size");
        CHECK(NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_READ) == 0, "map the composed frame");
        const guint8 *y = s->surfaceList[0].mappedAddr.addr[0];
        CHECK(y && y[1] == 70 && y[33] == 140, "both tiles are composed");
        NvBufSurfaceUnMap(s, 0, 0);
    }
    if (map.memory)
        gst_buffer_unmap(out, &map);
    if (out)
        gst_buffer_unref(out);
    teardown(push, recv, tiler, sink, src, caps, ctx.q);
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
}

/* Auto and GPU; deepstream-test3 asks for the GPU on every discrete-GPU host. */
static void test_nvmm_descriptor_from_device_batch(void)
{
    check_nvmm_descriptor_from_device_batch(0);
    check_nvmm_descriptor_from_device_batch(1);
}

/* DeepStream's tiler emits memory:NVMM, and nvdsosd draws on NVMM surfaces,
 * so a peer that takes both memories gets memory:NVMM. */
static void check_peer_taking_both_gets_nvmm(GstStaticPadTemplate *tmpl, const char *what)
{
    char msg[160];
    GstElement *tiler = make_tiler();
    if (!tiler)
        return;
    g_object_set(tiler, "rows", 1, "columns", 1, "width", 32, "height", 32, NULL);
    GstPad *sink = gst_element_get_static_pad(tiler, "sink");
    GstPad *src = gst_element_get_static_pad(tiler, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad_tmpl(&ctx, tmpl);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link tiler sink");
    snprintf(msg, sizeof msg, "link %s", what);
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, msg);
    CHECK(gst_element_set_state(tiler, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(32, 32);
    gst_caps_set_features(caps, 0, gst_caps_features_from_string("memory:NVMM"));
    CHECK(push_preamble(push, caps), "preamble");
    guint8 y = 90;
    GstBuffer *in = make_batch_nv12(32, 32, 1, &y, NVBUF_MEM_SYSTEM);
    CHECK(in && gst_pad_push(push, in) == GST_FLOW_OK, "push batch");
    snprintf(msg, sizeof msg, "%s gets memory:NVMM", what);
    CHECK(src_caps_nvmm(src), msg);
    GstBuffer *out = wait_buf(ctx.q, 2000);
    snprintf(msg, sizeof msg, "%s: the composed frame reaches the peer", what);
    CHECK(out && y_at(out, 32, 32, 5, 5) == 90, msg);
    if (out)
        gst_buffer_unref(out);
    teardown(push, recv, tiler, sink, src, caps, ctx.q);
}

static GstStaticPadTemplate any_sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void test_peer_taking_both_gets_nvmm(void)
{
    check_peer_taking_both_gets_nvmm(&nvmm_first_sink_tmpl, "NVMM-first peer (nvdsosd)");
    check_peer_taking_both_gets_nvmm(&any_sink_tmpl, "ANY peer (fakesink)");
}

/* ---- Layout, metadata and buffer-size contracts ------------------------------------------- */

/* Same layout as the custom-tile-config sample's CustomTile / CustomTileConfig
 * (src/apps/reference_apps/deepstream-custom-tile-config/nvdstilerconfig.h). */
typedef struct {
    uint32_t sourceId;
    float x;
    float y;
    float width;
    float height;
} TestCustomTile;

typedef struct {
    TestCustomTile *tiles;
    uint32_t length;
} TestCustomTileConfig;

static int fill_slot_rgba(NvBufSurface *s, guint idx, guint8 val)
{
    if (NvBufSurfaceMap(s, (int)idx, -1, NVBUF_MAP_WRITE) != 0)
        return 0;
    NvBufSurfaceParams *sp = &s->surfaceList[idx];
    guint8 *p = (guint8 *)sp->mappedAddr.addr[0];
    if (p) {
        for (guint row = 0; row < sp->planeParams.height[0]; row++)
            memset(p + row * sp->planeParams.pitch[0], val, sp->planeParams.width[0] * 4);
    }
    NvBufSurfaceUnMap(s, (int)idx, -1);
    return p != NULL;
}

/* A SYSTEM-memory batch of n slots: slot i carries source ids[i] and every
 * pixel (Y for NV12, all four bytes for RGBA) has value vals[i]. */
static GstBuffer *make_batch(NvBufSurfaceColorFormat cfmt, guint w, guint h, guint n,
                             const guint8 *vals, const guint *ids)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = cfmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *s = NULL;
    if (NvBufSurfaceCreate(&s, n, &p) != 0)
        return NULL;
    s->numFilled = n;
    gboolean rgba = cfmt == NVBUF_COLOR_FORMAT_RGBA;
    gboolean gray = cfmt == NVBUF_COLOR_FORMAT_GRAY8;
    for (guint i = 0; i < n && !gray; i++) {
        if (!(rgba ? fill_slot_rgba(s, i, vals[i]) : fill_slot_nv12(s, i, vals[i]))) {
            NvBufSurfaceDestroy(s);
            return NULL;
        }
    }
    GstVideoInfo info;
    GstVideoFormat vf = rgba ? GST_VIDEO_FORMAT_RGBA : GST_VIDEO_FORMAT_NV12;
    gst_video_info_set_format(&info, vf, (gint)w, (gint)h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, 0, info.size);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    NvDsBatchMeta *bm = nvds_create_batch_meta(n);
    for (guint i = 0; i < n; i++) {
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->pad_index = ids[i];
        fm->source_id = ids[i];
        fm->batch_id = i;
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

static NvDsFrameMeta *frame_for_source(NvDsBatchMeta *bm, guint source_id)
{
    for (NvDsFrameMetaList *l = bm ? bm->frame_meta_list : NULL; l; l = l->next) {
        NvDsFrameMeta *fm = l->data;
        if (fm->source_id == source_id)
            return fm;
    }
    return NULL;
}

/* One object in pipeline (streammux) coordinates, with its label at the box corner. */
static void add_box(GstBuffer *buf, guint source_id, float l, float t, float w, float h)
{
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(buf);
    NvDsFrameMeta *fm = frame_for_source(bm, source_id);
    if (!fm)
        return;
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(bm);
    obj->rect_params.left = l;
    obj->rect_params.top = t;
    obj->rect_params.width = w;
    obj->rect_params.height = h;
    obj->text_params.x_offset = (unsigned int)l;
    obj->text_params.y_offset = (unsigned int)t;
    nvds_add_obj_meta_to_frame(fm, obj, NULL);
}

static NvDsObjectMeta *first_obj(GstBuffer *buf, guint source_id)
{
    NvDsFrameMeta *fm = frame_for_source(gst_buffer_get_nvds_batch_meta(buf), source_id);
    return fm && fm->obj_meta_list ? fm->obj_meta_list->data : NULL;
}

static GstCaps *raw_caps(const char *fmt, gint w, gint h, gboolean nvmm)
{
    GstCaps *c =
        gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, fmt, "width", G_TYPE_INT, w,
                            "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
    if (nvmm)
        gst_caps_set_features(c, 0, gst_caps_features_from_string("memory:NVMM"));
    return c;
}

/* Links tiler between a push pad and a receiving pad, sends caps, pushes each
 * input buffer and collects the outputs. Returns the last flow return. */
typedef struct {
    GstElement *tiler;
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
} Harness;

/* A downstream sink that accepts any raw video, like a converter would, so
 * the tiler may renegotiate its output size. */
static gboolean recv_any_query(GstPad *pad, GstObject *parent, GstQuery *query)
{
    if (GST_QUERY_TYPE(query) == GST_QUERY_ACCEPT_CAPS) {
        gst_query_set_accept_caps_result(query, TRUE);
        return TRUE;
    }
    if (GST_QUERY_TYPE(query) == GST_QUERY_CAPS) {
        GstCaps *filter = NULL;
        gst_query_parse_caps(query, &filter);
        gst_query_set_caps_result(query, filter ? filter : GST_CAPS_ANY);
        return TRUE;
    }
    return gst_pad_query_default(pad, parent, query);
}

static gboolean harness_start(Harness *h, GstElement *tiler, GstCaps *caps)
{
    memset(h, 0, sizeof(*h));
    h->tiler = tiler;
    h->caps = caps;
    h->ctx.q = g_async_queue_new();
    h->sink = gst_element_get_static_pad(tiler, "sink");
    h->src = gst_element_get_static_pad(tiler, "src");
    h->push = make_push_pad();
    h->recv = make_recv_pad(&h->ctx);
    gst_pad_set_query_function(h->recv, recv_any_query);
    if (gst_pad_link(h->push, h->sink) != GST_PAD_LINK_OK ||
        gst_pad_link(h->src, h->recv) != GST_PAD_LINK_OK)
        return FALSE;
    if (gst_element_set_state(tiler, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        return FALSE;
    return push_preamble(h->push, caps);
}

static GstBuffer *harness_push(Harness *h, GstBuffer *in, GstFlowReturn *ret)
{
    GstFlowReturn r = in ? gst_pad_push(h->push, in) : GST_FLOW_ERROR;
    if (ret)
        *ret = r;
    return r == GST_FLOW_OK ? wait_buf(h->ctx.q, 2000) : NULL;
}

static void harness_stop(Harness *h)
{
    teardown(h->push, h->recv, h->tiler, h->sink, h->src, h->caps, h->ctx.q);
}

static gboolean src_caps_size(Harness *h, gint *w, gint *hh)
{
    GstCaps *cur = gst_pad_get_current_caps(h->src);
    gboolean ok = FALSE;
    if (cur) {
        GstStructure *s = gst_caps_get_structure(cur, 0);
        ok = gst_structure_get_int(s, "width", w) && gst_structure_get_int(s, "height", hh);
        gst_caps_unref(cur);
    }
    return ok;
}

static GstElement *tiler_with(guint rows, guint cols, guint w, guint h)
{
    GstElement *t = make_tiler();
    if (t)
        g_object_set(t, "rows", rows, "columns", cols, "width", w, "height", h, NULL);
    return t;
}

/* Issue #1056: the tiler emits one width x height frame per batch, so its
 * output buffer is exactly one output frame, whatever the input batch buffer
 * holds. A CPU streammux sends memory:NVMM caps with raw-pixel memory. */
static void test_output_buffer_is_one_frame(void)
{
    GstVideoInfo out_info;
    gst_video_info_set_format(&out_info, GST_VIDEO_FORMAT_NV12, 64, 32);
    for (int nvmm = 0; nvmm <= 1; nvmm++) {
        Harness h;
        GstElement *t = tiler_with(1, 2, 64, 32);
        if (!t)
            return;
        CHECK(harness_start(&h, t, raw_caps("NV12", 48, 24, nvmm)), "size harness start");
        gint ow = 0, oh = 0;
        CHECK(src_caps_size(&h, &ow, &oh) && ow == 64 && oh == 32,
              "output caps carry the width/height properties");
        guint8 v[2] = {50, 60};
        guint ids[2] = {0, 1};
        GstBuffer *out =
            harness_push(&h, make_batch(NVBUF_COLOR_FORMAT_NV12, 48, 24, 2, v, ids), NULL);
        CHECK(out != NULL, "batch produces an output frame");
        if (out) {
            CHECK(gst_buffer_get_size(out) == GST_VIDEO_INFO_SIZE(&out_info),
                  nvmm ? "NVMM input: output buffer is one 64x32 NV12 frame"
                       : "system input: output buffer is one 64x32 NV12 frame");
            gst_buffer_unref(out);
        }
        harness_stop(&h);
    }
}

/* Object boxes and label offsets are rescaled from the pipeline resolution
 * into the tile that shows their source. */
static void test_object_meta_scaled_into_tile(void)
{
    Harness h;
    /* 1x2 grid on 128x32: each tile is 64x32 for 32x32 sources (sx 2, sy 1). */
    GstElement *t = tiler_with(1, 2, 128, 32);
    if (!t)
        return;
    CHECK(harness_start(&h, t, raw_caps("NV12", 32, 32, FALSE)), "meta harness start");
    guint8 v[2] = {70, 140};
    guint ids[2] = {0, 1};
    GstBuffer *in = make_batch(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2, v, ids);
    add_box(in, 0, 4, 8, 10, 6);
    add_box(in, 1, 4, 8, 10, 6);
    GstBuffer *out = harness_push(&h, in, NULL);
    CHECK(out != NULL, "meta output");
    if (out) {
        NvDsObjectMeta *a = first_obj(out, 0);
        NvDsObjectMeta *b = first_obj(out, 1);
        CHECK(a && a->rect_params.left == 8 && a->rect_params.top == 8 &&
                  a->rect_params.width == 20 && a->rect_params.height == 6,
              "source 0 box scaled into tile 0");
        CHECK(b && b->rect_params.left == 72 && b->rect_params.top == 8 &&
                  b->rect_params.width == 20 && b->rect_params.height == 6,
              "source 1 box scaled and offset into tile 1");
        CHECK(b && b->text_params.x_offset == 72 && b->text_params.y_offset == 8,
              "source 1 label follows its box into tile 1");
        CHECK(y_at(out, 128, 32, 70, 16) == 140, "source 1 pixels fill tile 1");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

/* show-source N scales that one source to the full output, boxes included. */
static void test_show_source_meta_full_frame(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 2, 64, 64);
    if (!t)
        return;
    g_object_set(t, "show-source", 1, NULL);
    CHECK(harness_start(&h, t, raw_caps("NV12", 32, 32, FALSE)), "show harness start");
    guint8 v[2] = {30, 220};
    guint ids[2] = {0, 1};
    GstBuffer *in = make_batch(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2, v, ids);
    add_box(in, 1, 4, 8, 10, 6);
    add_box(in, 0, 4, 8, 10, 6);
    GstBuffer *out = harness_push(&h, in, NULL);
    CHECK(out != NULL, "show-source output");
    if (out) {
        CHECK(y_at(out, 64, 64, 2, 2) == 220 && y_at(out, 64, 64, 62, 62) == 220,
              "show-source=1 fills the whole output with source 1");
        NvDsObjectMeta *b = first_obj(out, 1);
        CHECK(b && b->rect_params.left == 8 && b->rect_params.top == 16 &&
                  b->rect_params.width == 20 && b->rect_params.height == 12,
              "show-source=1 box scaled to the full output");
        NvDsObjectMeta *a = first_obj(out, 0);
        CHECK(a && a->rect_params.left == 4 && a->rect_params.width == 10,
              "hidden source keeps its box untouched");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

/* show-source naming a source that is not in the batch shows nothing of the others. */
static void test_show_source_absent(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 2, 64, 32);
    if (!t)
        return;
    g_object_set(t, "show-source", 5, NULL);
    CHECK(harness_start(&h, t, raw_caps("NV12", 32, 32, FALSE)), "absent harness start");
    guint8 v[2] = {90, 200};
    guint ids[2] = {0, 1};
    GstBuffer *out = harness_push(&h, make_batch(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2, v, ids), NULL);
    CHECK(out != NULL, "absent show-source output");
    if (out) {
        guint8 a = y_at(out, 64, 32, 4, 4), b = y_at(out, 64, 32, 40, 4);
        CHECK(a != 90 && a != 200 && b != 90 && b != 200,
              "show-source of an absent source draws no other source");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

/* Tiles follow source_id, not the slot order in the batch; a source beyond
 * rows x columns has no tile. */
static void test_tiles_follow_source_id(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 2, 64, 32);
    if (!t)
        return;
    CHECK(harness_start(&h, t, raw_caps("NV12", 32, 32, FALSE)), "order harness start");
    guint8 v[3] = {40, 120, 250};
    guint ids[3] = {1, 0, 2};
    GstBuffer *in = make_batch(NVBUF_COLOR_FORMAT_NV12, 32, 32, 3, v, ids);
    add_box(in, 2, 4, 4, 8, 8);
    GstBuffer *out = harness_push(&h, in, NULL);
    CHECK(out != NULL, "order output");
    if (out) {
        CHECK(y_at(out, 64, 32, 4, 4) == 120, "source 0 (slot 1) lands in tile 0");
        CHECK(y_at(out, 64, 32, 40, 4) == 40, "source 1 (slot 0) lands in tile 1");
        NvDsObjectMeta *c = first_obj(out, 2);
        CHECK(c && c->rect_params.left == 4 && c->rect_params.width == 8,
              "source without a tile keeps its box untouched");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

/* square-seq-grid lays 4 sources out as 2x2 whatever rows/columns say. */
static void test_square_seq_grid(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 1, 64, 64);
    if (!t)
        return;
    g_object_set(t, "square-seq-grid", TRUE, NULL);
    CHECK(harness_start(&h, t, raw_caps("NV12", 16, 16, FALSE)), "square harness start");
    guint8 v[4] = {20, 80, 160, 240};
    guint ids[4] = {0, 1, 2, 3};
    GstBuffer *out = harness_push(&h, make_batch(NVBUF_COLOR_FORMAT_NV12, 16, 16, 4, v, ids), NULL);
    CHECK(out != NULL, "square output");
    if (out) {
        CHECK(y_at(out, 64, 64, 4, 4) == 20, "square grid source 0 top-left");
        CHECK(y_at(out, 64, 64, 40, 4) == 80, "square grid source 1 top-right");
        CHECK(y_at(out, 64, 64, 4, 40) == 160, "square grid source 2 bottom-left");
        CHECK(y_at(out, 64, 64, 40, 40) == 240, "square grid source 3 bottom-right");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

/* custom-tile-config: normalized rectangles replace the grid (rounding as in
 * custom_tiler_tile_pixels); a source without an entry is not drawn. */
static void test_custom_tile_config(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 2, 1000, 1000);
    if (!t)
        return;
    /* Source 1 in the bottom-right quarter; 0.5 + 0.501 is inside the 1.001
     * tolerance, rounds to 501 px and is clipped to the 1000 px canvas. */
    TestCustomTile tiles[1] = {{1, 0.5f, 0.5f, 0.501f, 0.501f}};
    TestCustomTileConfig cfg = {tiles, 1};
    g_object_set(t, "custom-tile-config", (gpointer)&cfg, NULL);
    gpointer back = NULL;
    g_object_get(t, "custom-tile-config", &back, NULL);
    CHECK(back == &cfg, "custom-tile-config is transfer-none");
    CHECK(harness_start(&h, t, raw_caps("NV12", 32, 32, FALSE)), "custom harness start");
    guint8 v[2] = {60, 180};
    guint ids[2] = {0, 1};
    GstBuffer *in = make_batch(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2, v, ids);
    add_box(in, 1, 0, 0, 32, 32);
    GstBuffer *out = harness_push(&h, in, NULL);
    CHECK(out != NULL, "custom output");
    if (out) {
        CHECK(y_at(out, 1000, 1000, 500, 500) == 180 && y_at(out, 1000, 1000, 999, 999) == 180,
              "source 1 fills its custom rectangle up to the canvas edge");
        guint8 above = y_at(out, 1000, 1000, 700, 499), left = y_at(out, 1000, 1000, 10, 10);
        CHECK(above != 180 && above != 60, "pixels outside every rectangle stay background");
        CHECK(left != 60, "source without a custom tile is not drawn");
        NvDsObjectMeta *b = first_obj(out, 1);
        CHECK(b && b->rect_params.left == 500 && b->rect_params.top == 500 &&
                  b->rect_params.width == 500 && b->rect_params.height == 500,
              "box rescaled into the clipped custom rectangle");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

/* A custom tile custom_tiler_tile_pixels rejects (past the canvas, NaN, zero
 * area) is rejected: the tiler does not produce a frame from it. */
static void test_custom_tile_rejected(void)
{
    const TestCustomTile bad[] = {
        {0, 0.8f, 0.0f, 0.5f, 1.0f},
        {0, 0.0f, 0.0f, NAN, 1.0f},
        {0, 0.0f, 0.0f, 0.0f, 1.0f},
        /* x + width is within 1.001 but x rounds past the 2000 px canvas. */
        {0, 1.0005f, 0.0f, 0.0005f, 1.0f},
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
        Harness h;
        GstElement *t = tiler_with(1, 1, 2000, 32);
        if (!t)
            return;
        TestCustomTile tile = bad[i];
        TestCustomTileConfig cfg = {&tile, 1};
        g_object_set(t, "custom-tile-config", (gpointer)&cfg, NULL);
        CHECK(harness_start(&h, t, raw_caps("NV12", 32, 32, FALSE)), "bad custom start");
        guint8 v = 99;
        guint id = 0;
        GstFlowReturn ret = GST_FLOW_OK;
        GstBuffer *out =
            harness_push(&h, make_batch(NVBUF_COLOR_FORMAT_NV12, 32, 32, 1, &v, &id), &ret);
        CHECK(ret != GST_FLOW_OK && out == NULL, "invalid custom tile is rejected");
        if (out)
            gst_buffer_unref(out);
        harness_stop(&h);
    }
}

static guint8 rgba_at(GstBuffer *buf, gint w, gint h, gint x, gint y)
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 v = 0;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 0;
    guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
    v = p[y * GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0) + x * 4];
    gst_video_frame_unmap(&f);
    return v;
}

/* RGBA is in the pad templates: an RGBA batch tiles into an RGBA output. */
static void test_rgba_batch(void)
{
    Harness h;
    GstElement *t = tiler_with(2, 1, 16, 32);
    if (!t)
        return;
    CHECK(harness_start(&h, t, raw_caps("RGBA", 8, 8, TRUE)), "rgba harness start");
    guint8 v[2] = {11, 222};
    guint ids[2] = {0, 1};
    GstBuffer *out = harness_push(&h, make_batch(NVBUF_COLOR_FORMAT_RGBA, 8, 8, 2, v, ids), NULL);
    CHECK(out != NULL, "rgba output");
    if (out) {
        CHECK(rgba_at(out, 16, 32, 3, 3) == 11, "RGBA source 0 in the top tile");
        CHECK(rgba_at(out, 16, 32, 15, 31) == 222, "RGBA source 1 in the bottom tile");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

/* NV12 variants of nvbufsurface.h (extended range, BT.709) are still NV12 pixels. */
static void test_nv12_colorimetry_variants(void)
{
    const NvBufSurfaceColorFormat fmts[] = {NVBUF_COLOR_FORMAT_NV12_ER, NVBUF_COLOR_FORMAT_NV12_709,
                                            NVBUF_COLOR_FORMAT_NV12_709_ER};
    for (guint i = 0; i < G_N_ELEMENTS(fmts); i++) {
        Harness h;
        GstElement *t = tiler_with(1, 1, 32, 32);
        if (!t)
            return;
        CHECK(harness_start(&h, t, raw_caps("NV12", 16, 16, FALSE)), "variant start");
        guint8 v = 123;
        guint id = 0;
        GstBuffer *out = harness_push(&h, make_batch(fmts[i], 16, 16, 1, &v, &id), NULL);
        CHECK(out && y_at(out, 32, 32, 31, 31) == 123, "NV12 variant surface is tiled");
        if (out)
            gst_buffer_unref(out);
        harness_stop(&h);
    }
}

/* A batch whose surface format does not match the negotiated caps cannot be
 * tiled into that format. */
static void test_surface_format_mismatch(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 1, 32, 32);
    if (!t)
        return;
    CHECK(harness_start(&h, t, raw_caps("NV12", 16, 16, FALSE)), "mismatch start");
    guint8 v = 5;
    guint id = 0;
    GstFlowReturn ret = GST_FLOW_OK;
    GstBuffer *out =
        harness_push(&h, make_batch(NVBUF_COLOR_FORMAT_RGBA, 16, 16, 1, &v, &id), &ret);
    CHECK(ret != GST_FLOW_OK, "RGBA surface under NV12 caps is an error");
    if (out)
        gst_buffer_unref(out);
    out = harness_push(&h, make_batch(NVBUF_COLOR_FORMAT_GRAY8, 16, 16, 1, &v, &id), &ret);
    CHECK(ret != GST_FLOW_OK, "GRAY8 surface (not in the templates) is an error");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* A plain video frame (no NvBufSurface, no batch meta) is source 0. */
static GstBuffer *plain_frame(GstVideoFormat fmt, gint w, gint h, guint8 val)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, fmt, w, h);
    GstBuffer *b = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    if (gst_video_frame_map(&f, &info, b, GST_MAP_WRITE)) {
        for (guint p = 0; p < GST_VIDEO_FRAME_N_PLANES(&f); p++) {
            guint8 *d = GST_VIDEO_FRAME_PLANE_DATA(&f, p);
            gint rows = GST_VIDEO_FRAME_COMP_HEIGHT(&f, p == 0 ? 0 : 1);
            gint stride = GST_VIDEO_FRAME_PLANE_STRIDE(&f, p);
            gboolean uv = fmt == GST_VIDEO_FORMAT_NV12 && p == 1;
            for (gint y = 0; y < rows; y++)
                memset(d + y * stride, uv ? 128 : val, (gsize)stride);
        }
        gst_video_frame_unmap(&f);
    }
    GST_BUFFER_PTS(b) = 0;
    return b;
}

static void test_plain_frame_input(void)
{
    struct {
        GstVideoFormat fmt;
        const char *name;
        gint show;
        gboolean drawn;
    } cases[] = {
        {GST_VIDEO_FORMAT_NV12, "NV12", -1, TRUE},
        {GST_VIDEO_FORMAT_RGBA, "RGBA", -1, TRUE},
        {GST_VIDEO_FORMAT_NV12, "NV12", 1, FALSE},
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); i++) {
        Harness h;
        GstElement *t = tiler_with(2, 2, 64, 32);
        if (!t)
            return;
        g_object_set(t, "show-source", cases[i].show, NULL);
        CHECK(harness_start(&h, t, raw_caps(cases[i].name, 16, 16, FALSE)), "plain start");
        GstBuffer *out = harness_push(&h, plain_frame(cases[i].fmt, 16, 16, 77), NULL);
        CHECK(out != NULL, "plain frame produces output");
        if (out) {
            gboolean rgba = cases[i].fmt == GST_VIDEO_FORMAT_RGBA;
            guint8 in0 = rgba ? rgba_at(out, 64, 32, 31, 15) : y_at(out, 64, 32, 31, 15);
            guint8 in1 = rgba ? rgba_at(out, 64, 32, 40, 4) : y_at(out, 64, 32, 40, 4);
            if (cases[i].drawn) {
                CHECK(in0 == 77, "plain frame is source 0 in tile 0");
                CHECK(in1 != 77, "plain frame stays inside tile 0");
            }
            else {
                CHECK(in0 != 77, "show-source=1 hides a plain source-0 frame");
            }
            gst_buffer_unref(out);
        }
        harness_stop(&h);
    }
}

/* width/height changed while PLAYING renegotiate the output size. */
static void test_resize_while_playing(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 1, 32, 32);
    if (!t)
        return;
    CHECK(harness_start(&h, t, raw_caps("NV12", 16, 16, FALSE)), "resize start");
    guint8 v = 66;
    guint id = 0;
    GstBuffer *out =
        harness_push(&h, make_batch(NVBUF_COLOR_FORMAT_NV12, 16, 16, 1, &v, &id), NULL);
    if (out)
        gst_buffer_unref(out);
    g_object_set(t, "width", 48, "height", 24, NULL);
    out = harness_push(&h, make_batch(NVBUF_COLOR_FORMAT_NV12, 16, 16, 1, &v, &id), NULL);
    gint w = 0, hh = 0;
    CHECK(src_caps_size(&h, &w, &hh) && w == 48 && hh == 24,
          "output caps follow width/height set while playing");
    if (out) {
        GstVideoInfo info;
        gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 48, 24);
        CHECK(gst_buffer_get_size(out) == GST_VIDEO_INFO_SIZE(&info), "resized output frame");
        CHECK(y_at(out, 48, 24, 47, 23) == 66, "resized output is filled by the source");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

/* The src pad answers video/x-raw at width x height, memory:NVMM first; the sink
 * pad accepts any size, in system memory or memory:NVMM. A filter narrows both. */
static void test_caps_queries(void)
{
    GstElement *t = tiler_with(1, 1, 320, 240);
    if (!t)
        return;
    GstPad *sink = gst_element_get_static_pad(t, "sink");
    GstPad *src = gst_element_get_static_pad(t, "src");
    GstCaps *srccaps = gst_pad_query_caps(src, NULL);
    GstStructure *s =
        srccaps && !gst_caps_is_empty(srccaps) ? gst_caps_get_structure(srccaps, 0) : NULL;
    gint w = 0, hh = 0;
    CHECK(s && gst_structure_get_int(s, "width", &w) && gst_structure_get_int(s, "height", &hh) &&
              w == 320 && hh == 240,
          "src caps fixed to width x height");
    /* memory:NVMM comes first, as the DeepStream tiler emits it, so a peer
     * that takes both gets the device surface. System memory follows for
     * peers that take only host frames. */
    GstCapsFeatures *first = s ? gst_caps_get_features(srccaps, 0) : NULL;
    CHECK(first && gst_caps_features_contains(first, "memory:NVMM"),
          "first src caps structure is memory:NVMM");
    gboolean sys_offered = FALSE;
    for (guint i = 1; srccaps && i < gst_caps_get_size(srccaps); i++) {
        GstCapsFeatures *f = gst_caps_get_features(srccaps, i);
        if (f && !gst_caps_features_contains(f, "memory:NVMM"))
            sys_offered = TRUE;
    }
    CHECK(sys_offered, "src caps offer system memory after memory:NVMM");
    if (srccaps)
        gst_caps_unref(srccaps);
    GstCaps *filter = raw_caps("RGBA", 640, 480, FALSE);
    GstCaps *sinkcaps = gst_pad_query_caps(sink, filter);
    CHECK(sinkcaps && !gst_caps_is_empty(sinkcaps), "sink accepts any input size");
    if (sinkcaps)
        gst_caps_unref(sinkcaps);
    gst_caps_unref(filter);
    filter = raw_caps("NV12", 640, 480, FALSE);
    GstCaps *bad = gst_pad_query_caps(src, filter);
    CHECK(bad && gst_caps_is_empty(bad), "src filter at another size is empty");
    if (bad)
        gst_caps_unref(bad);
    gst_caps_unref(filter);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(t);
}

static void test_property_roundtrip(void)
{
    GstElement *t = make_tiler();
    if (!t)
        return;
    g_object_set(t, "gpu-id", 3, "nvbuf-memory-type", 3, "show-source", 2, NULL);
    guint gpu = 0;
    gint mem = 0, show = 0;
    g_object_get(t, "gpu-id", &gpu, "nvbuf-memory-type", &mem, "show-source", &show, NULL);
    CHECK(gpu == 3, "gpu-id roundtrip");
    CHECK(mem == 3, "nvbuf-memory-type roundtrip (cuda-unified)");
    CHECK(show == 2, "show-source roundtrip");
    GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(t), "nvbuf-memory-type");
    GEnumClass *ec = ps ? g_type_class_ref(ps->value_type) : NULL;
    CHECK(ec && g_enum_get_value_by_nick(ec, "nvbuf-mem-cuda-device") &&
              g_enum_get_value_by_nick(ec, "nvbuf-mem-cuda-device")->value == 2,
          "nvbuf-mem-cuda-device is 2");
    if (ec)
        g_type_class_unref(ec);
    gst_object_unref(t);
}

/* Without NvDsBatchMeta, batch slot i is source i. */
static void test_surface_without_batch_meta(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 2, 64, 32);
    if (!t)
        return;
    CHECK(harness_start(&h, t, raw_caps("NV12", 32, 32, TRUE)), "no-meta start");
    guint8 v[2] = {45, 145};
    guint ids[2] = {0, 1};
    GstBuffer *in = make_batch(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2, v, ids);
    if (in) {
        NvDsMeta *m;
        gpointer state = NULL;
        while ((m = (NvDsMeta *)gst_buffer_iterate_meta(in, &state)) != NULL) {
            gst_buffer_remove_meta(in, (GstMeta *)m);
            state = NULL;
        }
        CHECK(gst_buffer_get_nvds_batch_meta(in) == NULL, "batch meta removed");
    }
    GstBuffer *out = harness_push(&h, in, NULL);
    CHECK(out != NULL, "no-meta output");
    if (out) {
        CHECK(y_at(out, 64, 32, 4, 4) == 45, "slot 0 in tile 0 without batch meta");
        CHECK(y_at(out, 64, 32, 40, 4) == 145, "slot 1 in tile 1 without batch meta");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

/* A slot without a frame meta still has its batch position as source id. */
static void test_slot_without_frame_meta(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 2, 64, 32);
    if (!t)
        return;
    CHECK(harness_start(&h, t, raw_caps("NV12", 32, 32, TRUE)), "partial-meta start");
    guint8 v[2] = {35, 135};
    guint ids[2] = {0, 1};
    GstBuffer *in = make_batch(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2, v, ids);
    NvDsBatchMeta *bm = in ? gst_buffer_get_nvds_batch_meta(in) : NULL;
    NvDsFrameMeta *fm1 = frame_for_source(bm, 1);
    if (fm1)
        nvds_remove_frame_meta_from_batch(bm, fm1);
    GstBuffer *out = harness_push(&h, in, NULL);
    CHECK(out != NULL, "partial-meta output");
    if (out) {
        CHECK(y_at(out, 64, 32, 40, 4) == 135, "slot 1 without frame meta lands in tile 1");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

/* DeepStream memory:NVMM convention: the buffer's single memory maps to the
 * NvBufSurface descriptor of the batch. */
static void test_surface_in_buffer_memory(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 2, 64, 32);
    if (!t)
        return;
    CHECK(harness_start(&h, t, raw_caps("NV12", 32, 32, TRUE)), "nvmm-memory start");
    guint8 v[2] = {55, 155};
    guint ids[2] = {0, 1};
    GstBuffer *in = make_batch(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2, v, ids);
    NvBufSurface *surf = NULL;
    if (in) {
        surf = gst_mini_object_steal_qdata(GST_MINI_OBJECT_CAST(in), nvq());
        gst_buffer_remove_all_memory(in);
        gst_buffer_append_memory(
            in, gst_memory_new_wrapped(0, surf, sizeof(*surf), 0, sizeof(*surf), NULL, NULL));
    }
    GstBuffer *out = harness_push(&h, in, NULL);
    CHECK(out != NULL, "nvmm-memory output");
    if (out) {
        CHECK(y_at(out, 64, 32, 4, 4) == 55, "descriptor slot 0 in tile 0");
        CHECK(y_at(out, 64, 32, 40, 4) == 155, "descriptor slot 1 in tile 1");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
    if (surf)
        NvBufSurfaceDestroy(surf);
}

/* A plain frame split across two memories is still one video frame. */
static void test_plain_frame_two_memories(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 1, 32, 32);
    if (!t)
        return;
    CHECK(harness_start(&h, t, raw_caps("NV12", 16, 16, FALSE)), "two-memory start");
    GstBuffer *in = plain_frame(GST_VIDEO_FORMAT_NV12, 16, 16, 88);
    GstMemory *whole = gst_buffer_get_all_memory(in);
    gsize half = gst_memory_get_sizes(whole, NULL, NULL) / 2;
    gst_buffer_remove_all_memory(in);
    gst_buffer_append_memory(in, gst_memory_share(whole, 0, (gssize)half));
    gst_buffer_append_memory(in, gst_memory_share(whole, (gssize)half, -1));
    gst_memory_unref(whole);
    GstBuffer *out = harness_push(&h, in, NULL);
    CHECK(out && y_at(out, 32, 32, 31, 31) == 88, "two-memory frame is tiled");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* An input buffer shorter than one frame of its caps is rejected. */
static void test_short_input_rejected(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 1, 32, 32);
    if (!t)
        return;
    CHECK(harness_start(&h, t, raw_caps("NV12", 16, 16, FALSE)), "short start");
    GstBuffer *in = gst_buffer_new_allocate(NULL, 10, NULL);
    gst_buffer_memset(in, 0, 0, 10);
    GstFlowReturn ret = GST_FLOW_OK;
    GstBuffer *out = harness_push(&h, in, &ret);
    CHECK(ret != GST_FLOW_OK, "10-byte buffer under 16x16 NV12 caps is an error");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* nvbufsurface.h: numFilled counts valid buffers of a batchSize batch; a
 * count past batchSize never reads past the batch. */
static void test_num_filled_past_batch(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 2, 64, 32);
    if (!t)
        return;
    CHECK(harness_start(&h, t, raw_caps("NV12", 32, 32, FALSE)), "numFilled start");
    guint8 v[2] = {25, 125};
    guint ids[2] = {0, 1};
    GstBuffer *in = make_batch(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2, v, ids);
    NvBufSurface *surf = in ? gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(in), nvq()) : NULL;
    if (surf)
        surf->numFilled = surf->batchSize + 3;
    GstBuffer *out = harness_push(&h, in, NULL);
    CHECK(out != NULL, "numFilled output");
    if (out) {
        CHECK(y_at(out, 64, 32, 4, 4) == 25 && y_at(out, 64, 32, 40, 4) == 125,
              "the batchSize slots are tiled");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
}

/* nvbufsurface.h: numFilled is the number of valid buffers. A batch with
 * nothing filled tiles nothing: the output is the cleared frame. */
static void test_num_filled_zero(void)
{
    Harness h;
    GstElement *t = tiler_with(1, 2, 64, 32);
    if (!t)
        return;
    CHECK(harness_start(&h, t, raw_caps("NV12", 32, 32, FALSE)), "numFilled 0 start");
    guint8 v[2] = {25, 125};
    guint ids[2] = {0, 1};
    GstBuffer *in = make_batch(NVBUF_COLOR_FORMAT_NV12, 32, 32, 2, v, ids);
    NvBufSurface *surf = in ? gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(in), nvq()) : NULL;
    if (surf)
        surf->numFilled = 0;
    GstBuffer *out = harness_push(&h, in, NULL);
    CHECK(out != NULL, "numFilled 0 output");
    if (out) {
        CHECK(y_at(out, 64, 32, 4, 4) != 25 && y_at(out, 64, 32, 40, 4) != 125,
              "no slot of an empty batch is tiled");
        gst_buffer_unref(out);
    }
    harness_stop(&h);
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
    test_nvmm_only_peer_gets_nvmm();
    test_nvmm_descriptor_from_device_batch();
    test_peer_taking_both_gets_nvmm();
    test_show_source_zooms();
    test_yaml_parse_tiler();
    test_output_buffer_is_one_frame();
    test_object_meta_scaled_into_tile();
    test_show_source_meta_full_frame();
    test_show_source_absent();
    test_tiles_follow_source_id();
    test_square_seq_grid();
    test_custom_tile_config();
    test_custom_tile_rejected();
    test_rgba_batch();
    test_nv12_colorimetry_variants();
    test_surface_format_mismatch();
    test_plain_frame_input();
    test_resize_while_playing();
    test_caps_queries();
    test_property_roundtrip();
    test_surface_without_batch_meta();
    test_slot_without_frame_meta();
    test_surface_in_buffer_memory();
    test_plain_frame_two_memories();
    test_short_input_rejected();
    test_num_filled_past_batch();
    test_num_filled_zero();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvmultistreamtiler: all checks passed\n");
    return 0;
}
