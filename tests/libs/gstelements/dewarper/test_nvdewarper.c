/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdewarper (packet #184).
 *
 * Derived BEFORE implementation from:
 *   DS 9.1 Gst-nvdewarper docs (gpu-id, config-file, source-id,
 *     num-batch-buffers, num-output-buffers, nvbuf-memory-type,
 *     interpolation-method, silent, dewarper-lib-version)
 *   GREEN nvdewarper_property_parser.h keys (output-width/height,
 *     dewarp-dump-frames, projection-type, focal-length, …)
 *   includes/nvds_dewarper_meta.h (NvDewarperSurfaceMeta)
 *   includes/gstnvdsmeta.h (NVDS_DEWARPER_GST_META)
 *   Packet gate: identity/scale remap at a documented sample point;
 *     unknown config keys warn+continue; host path always.
 *
 * Identity (projection-type=3, equal W/H, equal f/c, zero rot/dist):
 *   dst(x,y) samples src(x,y). Sample (8,4) on 32x16.
 * Scale (surface 32x16, output 64x32, then bilinear):
 *   sx=(x+0.5)*sw/dw-0.5; dst(16,8) → src(7.75,3.75) inside 4x4 block.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdewarper.h"
#include "gstnvdsmeta.h"
#include "nvds_dewarper_meta.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"

#ifndef DEWARPER_FIXTURE_DIR
#define DEWARPER_FIXTURE_DIR "."
#endif

#ifdef DEWARPER_TEST_WRAP_SURFACE_FAILURES
static gboolean fail_output_surface_alloc;
static gboolean fail_second_surface_map;

int __real_NvBufSurfaceCreate(NvBufSurface **surf, guint batchSize,
                              NvBufSurfaceCreateParams *params);
int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, guint batchSize,
                              NvBufSurfaceCreateParams *params)
{
    if (fail_output_surface_alloc) {
        if (surf)
            *surf = NULL;
        return -1;
    }
    return __real_NvBufSurfaceCreate(surf, batchSize, params);
}

int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (fail_second_surface_map && index == 1)
        return -1;
    return __real_NvBufSurfaceMap(surf, index, plane, type);
}
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define MARK_R 200
#define MARK_G 10
#define MARK_B 20
#define MARK_A 255

static GstElement *make_dw(void)
{
    GstElement *e = gst_element_factory_make("nvdewarper", NULL);
    CHECK(e != NULL, "factory nvdewarper");
    return e;
}

static void test_factory(void)
{
    GstElement *e = make_dw();
    if (!e)
        return;
    CHECK(g_strcmp0(G_OBJECT_TYPE_NAME(e), "GstNvDewarper") == 0, "GType name GstNvDewarper");
    gst_object_unref(e);
}

static void test_properties_exist(void)
{
    GstElement *e = make_dw();
    if (!e)
        return;
    static const char *names[] = {"silent",    "config-file",       "dewarper-lib-version",
                                  "gpu-id",    "num-batch-buffers", "num-output-buffers",
                                  "source-id", "nvbuf-memory-type", "interpolation-method"};
    for (int i = 0; i < (int)G_N_ELEMENTS(names); i++) {
        GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), names[i]);
        CHECK(ps != NULL, names[i]);
    }
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(e), "warp-shader") == NULL,
          "no invented GObject key");
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_dw();
    if (!e)
        return;
    gboolean silent = TRUE;
    guint gpu = 99, src = 99, nbatch = 0, nout = 0;
    gint mem = -1, interp = -1;
    gchar *cfg = (gchar *)"x", *ver = NULL;
    g_object_get(e, "silent", &silent, "gpu-id", &gpu, "source-id", &src, "num-batch-buffers",
                 &nbatch, "num-output-buffers", &nout, "nvbuf-memory-type", &mem,
                 "interpolation-method", &interp, "config-file", &cfg, "dewarper-lib-version", &ver,
                 NULL);
    CHECK(silent == FALSE, "silent default false");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(src == 0, "source-id default 0");
    CHECK(nbatch == 4, "num-batch-buffers default 4");
    CHECK(nout == 4, "num-output-buffers default 4");
    CHECK(mem == 0, "nvbuf-memory-type default 0");
    CHECK(interp == 6, "interpolation-method default 6 (NvBufSurfTransformInter_Default)");
    CHECK(cfg == NULL || cfg[0] == 0, "config-file default empty");
    CHECK(ver && ver[0], "dewarper-lib-version readable");
    g_free(cfg);
    g_free(ver);
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_dw();
    if (!e)
        return;
    gboolean silent = TRUE;
    guint gpu = 0, src = 0, nbatch = 0, nout = 0;
    g_object_set(e, "silent", TRUE, "gpu-id", 1, "source-id", 6, "num-batch-buffers", 2,
                 "num-output-buffers", 8, NULL);
    g_object_get(e, "silent", &silent, "gpu-id", &gpu, "source-id", &src, "num-batch-buffers",
                 &nbatch, "num-output-buffers", &nout, NULL);
    CHECK(silent == TRUE, "silent roundtrip");
    CHECK(gpu == 1, "gpu-id roundtrip");
    CHECK(src == 6, "source-id roundtrip");
    CHECK(nbatch == 2, "num-batch-buffers roundtrip");
    CHECK(nout == 8, "num-output-buffers roundtrip");
    gst_object_unref(e);
}

static void test_caps_rgba(void)
{
    GstElement *e = make_dw();
    if (!e)
        return;
    GstPad *sink = gst_element_get_static_pad(e, "sink");
    GstPad *src = gst_element_get_static_pad(e, "src");
    CHECK(sink && src, "pads");
    GstCaps *sc = gst_pad_query_caps(sink, NULL);
    gchar *s = gst_caps_to_string(sc);
    CHECK(s && strstr(s, "RGBA"), "sink RGBA");
    g_free(s);
    gst_caps_unref(sc);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(e);
}

static void test_config_unknown_keys_continue(void)
{
    GstElement *e = make_dw();
    if (!e)
        return;
    char path[512];
    snprintf(path, sizeof path, "%s/config_dewarper_unknown.txt", DEWARPER_FIXTURE_DIR);
    g_object_set(e, "config-file", path, "source-id", 3, NULL);
    guint nbatch = 0;
    gchar *got = NULL;
    g_object_get(e, "num-batch-buffers", &nbatch, "config-file", &got, NULL);
    CHECK(nbatch == 2, "num-batch-buffers from config after unknown keys");
    CHECK(got && strstr(got, "config_dewarper_unknown.txt"), "config-file stored");
    g_free(got);
    gst_object_unref(e);
}

static GstCaps *rgba_caps(gint w, gint h)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width", G_TYPE_INT,
                               w, "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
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

/* 4x4 marker block at (6,2)-(9,5); sample (8,4) sits in the interior. */
static void paint_marker(guint8 *p, gint stride, gint w, gint h)
{
    gint x, y;
    memset(p, 0, (size_t)stride * (size_t)h);
    (void)w;
    for (y = 2; y <= 5; y++) {
        for (x = 6; x <= 9; x++) {
            guint8 *px = p + y * stride + x * 4;
            px[0] = MARK_R;
            px[1] = MARK_G;
            px[2] = MARK_B;
            px[3] = MARK_A;
        }
    }
}

static GstBuffer *make_rgba_host(gint w, gint h)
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
    paint_marker(map.data, (gint)info.stride[0], w, h);
    gst_buffer_unmap(buf, &map);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, w, h);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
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
    if (!p || x < 0 || y < 0 || x >= w || y >= h) {
        gst_video_frame_unmap(&f);
        return 0;
    }
    memcpy(out, p + y * stride + x * 4, 4);
    gst_video_frame_unmap(&f);
    return 1;
}

static int near_mark(const guint8 px[4])
{
    return abs((int)px[0] - MARK_R) <= 8 && abs((int)px[1] - MARK_G) <= 8 &&
           abs((int)px[2] - MARK_B) <= 8;
}

static NvDewarperSurfaceMeta *find_dewarp_meta(GstBuffer *buf)
{
    gpointer state = NULL;
    GstMeta *meta;
    while ((meta = gst_buffer_iterate_meta(buf, &state))) {
        NvDsMeta *m;
        if (meta->info->api != NVDS_META_API_TYPE)
            continue;
        m = (NvDsMeta *)meta;
        if (m->meta_type == NVDS_DEWARPER_GST_META)
            return (NvDewarperSurfaceMeta *)m->meta_data;
    }
    return NULL;
}

static guint count_nvds_meta_type(GstBuffer *buf, gint type)
{
    gpointer state = NULL;
    GstMeta *meta;
    guint count = 0;
    while ((meta = gst_buffer_iterate_meta(buf, &state))) {
        if (meta->info->api == NVDS_META_API_TYPE && ((NvDsMeta *)meta)->meta_type == type)
            count++;
    }
    return count;
}

static gpointer copy_prior_meta(gpointer data, gpointer user_data)
{
    (void)user_data;
    return g_memdup2(data, sizeof(NvDewarperSurfaceMeta));
}

static void free_prior_meta(gpointer data, gpointer user_data)
{
    (void)user_data;
    g_free(data);
}

static GstBuffer *run_cfg_with_prior_meta(const char *cfg_name, gint in_w, gint in_h,
                                          guint source_id, gboolean add_prior_meta)
{
    GstElement *e = make_dw();
    GstBuffer *out = NULL;
    char path[512];
    GstPad *sink, *src, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *in;
    if (!e)
        return NULL;
    snprintf(path, sizeof path, "%s/%s", DEWARPER_FIXTURE_DIR, cfg_name);
    g_object_set(e, "config-file", path, "source-id", source_id, NULL);
    sink = gst_element_get_static_pad(e, "sink");
    src = gst_element_get_static_pad(e, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(e, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    caps = rgba_caps(in_w, in_h);
    CHECK(push_preamble(push, caps, "nvdewarper"), "preamble");
    in = make_rgba_host(in_w, in_h);
    CHECK(in != NULL, "host RGBA input");
    if (in && add_prior_meta) {
        NvDewarperSurfaceMeta *prior = g_new0(NvDewarperSurfaceMeta, 1);
        NvDewarperSurfaceMeta *other = g_new0(NvDewarperSurfaceMeta, 1);
        NvDsMeta *meta, *unrelated;
        prior->source_id = 99;
        prior->num_filled_surfaces = 1;
        prior->index[0] = 99;
        meta = gst_buffer_add_nvds_meta(in, prior, NULL, copy_prior_meta, free_prior_meta);
        CHECK(meta != NULL, "prior Dewarper metadata attached to input");
        if (meta)
            meta->meta_type = NVDS_DEWARPER_GST_META;
        else
            g_free(prior);
        unrelated = gst_buffer_add_nvds_meta(in, other, NULL, copy_prior_meta, free_prior_meta);
        CHECK(unrelated != NULL, "unrelated NvDsMeta attached to input");
        if (unrelated)
            unrelated->meta_type = NVDS_DECODER_GST_META;
        else
            g_free(other);
    }
    if (in)
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push");
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "dewarper emitted");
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
    return out;
}

static GstBuffer *run_cfg(const char *cfg_name, gint in_w, gint in_h, guint source_id)
{
    return run_cfg_with_prior_meta(cfg_name, in_w, in_h, source_id, FALSE);
}

static void test_identity_sample(void)
{
    GstBuffer *out = run_cfg("config_dewarper_identity.txt", 32, 16, 6);
    guint8 px[4], black[4];
    NvDewarperSurfaceMeta *sm;
    if (!out)
        return;
    CHECK(rgba_at(out, 32, 16, 8, 4, px), "read identity sample (8,4)");
    CHECK(near_mark(px), "identity: dst(8,4) equals src marker");
    CHECK(rgba_at(out, 32, 16, 0, 0, black), "read (0,0)");
    CHECK(black[0] <= 8 && black[1] <= 8 && black[2] <= 8, "identity: outside marker stays dark");
    sm = find_dewarp_meta(out);
    CHECK(sm != NULL, "NVDS_DEWARPER_GST_META attached");
    if (sm) {
        CHECK(sm->source_id == 6, "NvDewarperSurfaceMeta.source_id");
        CHECK(sm->num_filled_surfaces >= 1, "num_filled_surfaces");
        CHECK(sm->type[0] == NVDS_META_SURFACE_PERSPECTIVE_PERSPECTIVE,
              "surface type perspective-perspective");
    }
    gst_buffer_unref(out);
}

/* The header promises metadata for each filled view, in output-slot order.
 * GstMeta copy and the batch/frame bridge must own independent payloads. */
static void test_multi_view_metadata(void)
{
    GstBuffer *out = run_cfg("config_dewarper_meta_multi.txt", 32, 16, 42);
    NvDewarperSurfaceMeta *sm, *copied, *bridged;
    GstBuffer *copy;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *frame;
    NvDsUserMeta *user;
    NvBufSurface *surface;
    if (!out)
        return;
    sm = find_dewarp_meta(out);
    CHECK(sm != NULL, "multi-view metadata attached");
    if (!sm) {
        gst_buffer_unref(out);
        return;
    }
    CHECK(sm->source_id == 42, "configured camera source-id");
    CHECK(sm->num_filled_surfaces == 2, "batch cap limits filled metadata views");
    CHECK(sm->type[0] == NVDS_META_SURFACE_PERSPECTIVE_PERSPECTIVE && sm->index[0] == 11,
          "first output slot has configured type and surface-index");
    CHECK(sm->type[1] == NVDS_META_SURFACE_FISH_PERSPECTIVE && sm->index[1] == 7,
          "second output slot has configured type and surface-index");
    CHECK(sm->type[2] == 0 && sm->index[2] == 0, "unfilled metadata slots stay zero");
    surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out),
                                        g_quark_from_static_string("nvbufsurface"));
    CHECK(surface != NULL, "multi-view output has NvBufSurface");
    if (surface)
        CHECK(surface->numFilled == sm->num_filled_surfaces,
              "metadata count agrees with produced surface slots");

    copy = gst_buffer_copy(out);
    copied = find_dewarp_meta(copy);
    CHECK(copied && copied != sm, "GstBuffer copy owns a separate metadata payload");
    gst_buffer_unref(out);
    if (copied)
        CHECK(copied->num_filled_surfaces == 2 && copied->index[1] == 7,
              "copied metadata survives original buffer release");

    batch = nvds_create_batch_meta(1);
    frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    nvds_copy_gst_meta_to_frame_meta(copy, batch, frame);
    user = frame->frame_user_meta_list ? frame->frame_user_meta_list->data : NULL;
    CHECK(user && user->base_meta.meta_type == (NvDsMetaType)NVDS_DEWARPER_GST_META,
          "frame bridge retains dewarper meta type");
    bridged = user ? user->user_meta_data : NULL;
    CHECK(bridged && bridged != copied, "frame bridge owns a separate metadata payload");
    gst_buffer_unref(copy);
    if (bridged)
        CHECK(bridged->source_id == 42 && bridged->num_filled_surfaces == 2 &&
                  bridged->index[0] == 11 && bridged->index[1] == 7,
              "bridged metadata survives GstBuffer release");
    nvds_destroy_batch_meta(batch);
}

/* The outgoing metadata describes this output buffer's views. A second pass
 * through dewarper must replace an inherited record from an earlier pass. */
static void test_metadata_replaces_prior_dewarp_record(void)
{
    GstBuffer *out = run_cfg_with_prior_meta("config_dewarper_meta_multi.txt", 32, 16, 42, TRUE);
    NvDewarperSurfaceMeta *sm;
    if (!out)
        return;
    CHECK(count_nvds_meta_type(out, NVDS_DEWARPER_GST_META) == 1,
          "output has one current Dewarper metadata record");
    CHECK(count_nvds_meta_type(out, NVDS_DECODER_GST_META) == 1,
          "unrelated upstream metadata remains on output");
    sm = find_dewarp_meta(out);
    CHECK(sm && sm->source_id == 42 && sm->num_filled_surfaces == 2 && sm->index[0] == 11 &&
              sm->index[1] == 7,
          "Dewarper metadata describes this pass's configured views");
    gst_buffer_unref(out);
}

static void test_metadata_when_multi_view_allocation_fails(void)
{
#ifdef DEWARPER_TEST_WRAP_SURFACE_FAILURES
    GstBuffer *out;
    NvDewarperSurfaceMeta *sm;
    NvBufSurface *surface;
    fail_output_surface_alloc = TRUE;
    out = run_cfg("config_dewarper_meta_multi.txt", 32, 16, 42);
    fail_output_surface_alloc = FALSE;
    if (!out)
        return;
    surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out),
                                        g_quark_from_static_string("nvbufsurface"));
    CHECK(surface == NULL, "failed allocation did not attach a phantom batch surface");
    sm = find_dewarp_meta(out);
    CHECK(sm != NULL, "first raw view still carries dewarper metadata");
    if (sm) {
        CHECK(sm->num_filled_surfaces == 1,
              "metadata must not claim second view when batch allocation failed");
        CHECK(sm->index[0] == 11 && sm->index[1] == 0,
              "metadata only describes the emitted first view");
    }
    gst_buffer_unref(out);
#endif
}

static void test_metadata_when_second_view_fails(void)
{
#ifdef DEWARPER_TEST_WRAP_SURFACE_FAILURES
    GstBuffer *out;
    NvDewarperSurfaceMeta *sm;
    NvBufSurface *surface;
    fail_second_surface_map = TRUE;
    out = run_cfg("config_dewarper_meta_multi.txt", 32, 16, 42);
    fail_second_surface_map = FALSE;
    if (!out)
        return;
    surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out),
                                        g_quark_from_static_string("nvbufsurface"));
    sm = find_dewarp_meta(out);
    CHECK(surface && sm, "first view remains available after second view failure");
    if (surface && sm) {
        CHECK(surface->numFilled == 1 && sm->num_filled_surfaces == 1,
              "surface and metadata counts exclude failed second view");
        CHECK(sm->index[0] == 11 && sm->index[1] == 0,
              "failed second view is absent from metadata");
    }
    gst_buffer_unref(out);
#endif
}

static void test_scale_sample(void)
{
    GstBuffer *out = run_cfg("config_dewarper_scale.txt", 32, 16, 0);
    guint8 px[4];
    if (!out)
        return;
    CHECK(rgba_at(out, 64, 32, 16, 8, px), "read scale sample (16,8)");
    CHECK(near_mark(px), "scale: dst(16,8) samples marker block via bilinear");
    gst_buffer_unref(out);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdewarper_register(NULL), "register nvdewarper");
    test_factory();
    test_properties_exist();
    test_property_defaults();
    test_property_roundtrip();
    test_caps_rgba();
    test_config_unknown_keys_continue();
    test_identity_sample();
    test_multi_view_metadata();
    test_metadata_replaces_prior_dewarp_record();
    test_metadata_when_multi_view_allocation_fails();
    test_metadata_when_second_view_fails();
    test_scale_sample();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdewarper: all checks passed\n");
    return 0;
}
