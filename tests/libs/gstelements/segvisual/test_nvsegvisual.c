/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvsegvisual.
 *
 * Derived from the public DS 9.1 gst-nvsegvisual table
 * (gpu-id / width / height) plus deepstream_segvisual_bin.c
 * (batch-size) BEFORE implementation. Overlay: NvDsInferSegmentationMeta
 * class map on frame user meta (DS plugin inputs) → colored overlay;
 * ≥1 pixel changed vs the input fill. Host path always runs.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>
#include <gst/check/gstharness.h>

#include "gstnvsegvisual.h"
#include "gstnvdsmeta.h"
#include "gstnvdsinfer.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstElement *make_seg(void)
{
    GstElement *e = gst_element_factory_make("nvsegvisual", NULL);
    CHECK(e != NULL, "factory nvsegvisual");
    return e;
}

static void test_factory(void)
{
    GstElement *e = make_seg();
    GstElementFactory *f;
    GstPad *p;
    if (!e)
        return;
    CHECK(g_strcmp0(G_OBJECT_TYPE_NAME(e), "GstNvSegVisual") == 0, "GType name");
    f = gst_element_get_factory(e);
    CHECK(f && gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
          "rank PRIMARY");
    p = gst_element_get_static_pad(e, "sink");
    CHECK(p != NULL, "pad sink");
    if (p)
        gst_object_unref(p);
    p = gst_element_get_static_pad(e, "src");
    CHECK(p != NULL, "pad src");
    if (p)
        gst_object_unref(p);
    gst_object_unref(e);
}

static void test_properties_exist(void)
{
    GstElement *e = make_seg();
    static const char *names[] = {"gpu-id", "width", "height", "batch-size", "unique-id", "alpha"};
    int i;
    if (!e)
        return;
    for (i = 0; i < (int)G_N_ELEMENTS(names); i++) {
        GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), names[i]);
        CHECK(ps != NULL, names[i]);
    }
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_seg();
    guint gpu = 99, w = 0, h = 0, batch = 0, uid = 99;
    gfloat alpha = -1.0f;
    if (!e)
        return;
    g_object_get(e, "gpu-id", &gpu, "width", &w, "height", &h, "batch-size", &batch, "unique-id",
                 &uid, "alpha", &alpha, NULL);
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(w == 1280, "width default 1280");
    CHECK(h == 720, "height default 720");
    CHECK(batch == 1, "batch-size default 1");
    CHECK(uid == 0, "unique-id default 0");
    CHECK(alpha > 0.49f && alpha < 0.51f, "alpha default 0.5");
    g_object_set(e, "gpu-id", 1u, "width", 512u, "height", 512u, "batch-size", 2u, "unique-id", 7u,
                 "alpha", 0.25f, NULL);
    gpu = w = h = batch = uid = 0;
    alpha = 0.0f;
    g_object_get(e, "gpu-id", &gpu, "width", &w, "height", &h, "batch-size", &batch, "unique-id",
                 &uid, "alpha", &alpha, NULL);
    CHECK(gpu == 1 && w == 512 && h == 512, "width/height/gpu roundtrip");
    CHECK(batch == 2 && uid == 7, "batch-size/unique-id roundtrip");
    CHECK(alpha > 0.24f && alpha < 0.26f, "alpha roundtrip");
    gst_object_unref(e);
}

static GstBuffer *alloc_rgba(gint w, gint h, guint8 fill)
{
    GstVideoInfo info;
    GstBuffer *buf;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    CHECK(buf != NULL, "alloc rgba");
    if (buf)
        gst_buffer_memset(buf, 0, fill, info.size);
    return buf;
}

static GstBuffer *push_frame(GstElement *seg, GstBuffer *in, int w, int h)
{
    char caps[192];
    GstHarness *harness;
    GstFlowReturn fr;
    GstBuffer *out;
    g_snprintf(caps, sizeof(caps), "video/x-raw,format=RGBA,width=%d,height=%d,framerate=30/1", w,
               h);
    harness = gst_harness_new_with_element(seg, "sink", "src");
    CHECK(harness != NULL, "harness");
    gst_harness_set_caps_str(harness, caps, caps);
    fr = gst_harness_push(harness, in);
    CHECK(fr == GST_FLOW_OK, "harness push");
    out = gst_harness_try_pull(harness);
    CHECK(out != NULL, "harness pull");
    gst_harness_teardown(harness);
    return out;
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

static void release_seg_meta(gpointer data, gpointer user_data)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    NvDsInferSegmentationMeta *m;
    (void)user_data;
    if (!um)
        return;
    m = (NvDsInferSegmentationMeta *)um->user_meta_data;
    if (!m)
        return;
    g_free(m->class_map);
    g_free(m);
    um->user_meta_data = NULL;
}

static void attach_class_map(GstBuffer *buf, guint mw, guint mh, guint x0, guint y0, guint x1,
                             guint y1, gint cls)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    NvDsUserMeta *um;
    NvDsInferSegmentationMeta *meta;
    guint x, y;
    nvds_add_frame_meta_to_batch(batch, frame);
    um = nvds_acquire_user_meta_from_pool(batch);
    meta = g_new0(NvDsInferSegmentationMeta, 1);
    meta->classes = 2;
    meta->width = mw;
    meta->height = mh;
    meta->unique_id = 1;
    meta->class_map = g_new0(gint, mw * mh);
    for (y = y0; y < y1 && y < mh; y++)
        for (x = x0; x < x1 && x < mw; x++)
            meta->class_map[y * mw + x] = cls;
    um->user_meta_data = meta;
    um->base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
    um->base_meta.release_func = release_seg_meta;
    nvds_add_user_meta_to_frame(frame, um);
    {
        NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                               nvds_batch_meta_release_func);
        CHECK(m != NULL, "attach segmentation user meta");
        if (m)
            m->meta_type = NVDS_BATCH_GST_META;
    }
}

static void test_passthrough_no_meta(void)
{
    GstElement *seg = make_seg();
    GstBuffer *in, *out;
    if (!seg)
        return;
    in = alloc_rgba(32, 32, 40);
    out = push_frame(seg, in, 32, 32);
    if (out) {
        CHECK(px_at(out, 32, 32, 4, 4, 0) == 40, "no meta: pixel unchanged");
        gst_buffer_unref(out);
    }
    gst_object_unref(seg);
}

static void test_class_map_overlay(void)
{
    GstElement *seg = make_seg();
    GstBuffer *in, *out;
    guint8 r_fg, r_bg, g_fg;
    if (!seg)
        return;
    g_object_set(seg, "width", 8u, "height", 8u, "alpha", 0.5f, NULL);
    in = alloc_rgba(32, 32, 40);
    /* 8×8 class map; class 1 block at [2,4)×[2,4) → frame [8,16)×[8,16). */
    attach_class_map(in, 8, 8, 2, 2, 4, 4, 1);
    out = push_frame(seg, in, 32, 32);
    if (!out) {
        gst_object_unref(seg);
        return;
    }
    r_fg = px_at(out, 32, 32, 10, 10, 0);
    g_fg = px_at(out, 32, 32, 10, 10, 1);
    r_bg = px_at(out, 32, 32, 1, 1, 0);
    CHECK(r_fg != 40, "class-1 region pixel changed");
    CHECK(r_fg > 80, "class-1 overlay pulls toward red");
    CHECK(g_fg < 40, "class-1 overlay is not a no-op green wash");
    CHECK(r_bg == 40, "background class-0 pixel unchanged");
    gst_buffer_unref(out);
    gst_object_unref(seg);
}

static void test_object_mask_overlay(void)
{
    GstElement *seg = make_seg();
    GstBuffer *in, *out;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *frame;
    NvDsObjectMeta *obj;
    guint8 r;
    if (!seg)
        return;
    in = alloc_rgba(32, 32, 16);
    batch = nvds_create_batch_meta(1);
    frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->rect_params.left = 4;
    obj->rect_params.top = 4;
    obj->rect_params.width = 8;
    obj->rect_params.height = 8;
    obj->mask_params.width = 4;
    obj->mask_params.height = 4;
    obj->mask_params.threshold = 0.5f;
    obj->mask_params.size = 4 * 4 * sizeof(float);
    obj->mask_params.data = g_new0(float, 16);
    obj->mask_params.data[0] = 1.0f;
    obj->mask_params.data[1] = 1.0f;
    obj->mask_params.data[4] = 1.0f;
    obj->mask_params.data[5] = 1.0f;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    {
        NvDsMeta *m = gst_buffer_add_nvds_meta(in, batch, NULL, nvds_batch_meta_copy_func,
                                               nvds_batch_meta_release_func);
        CHECK(m != NULL, "attach object mask meta");
        if (m)
            m->meta_type = NVDS_BATCH_GST_META;
    }
    out = push_frame(seg, in, 32, 32);
    if (!out) {
        gst_object_unref(seg);
        return;
    }
    r = px_at(out, 32, 32, 4, 4, 0);
    CHECK(r != 16, "object mask overlay changed a pixel");
    gst_buffer_unref(out);
    gst_object_unref(seg);
}

static void test_edge_masks_properties_and_nv12(void)
{
    GstElement *seg = make_seg();
    if (!seg)
        return;
    /* Property roundtrip including original-background, unique-id, batch-size, gpu-id. */
    g_object_set(seg, "gpu-id", 1u, "width", 64u, "height", 48u, "batch-size", 4u, "unique-id", 7u,
                 "alpha", 0.0f, "original-background", TRUE, NULL);
    guint gpu = 0, w = 0, h = 0, bs = 0, uid = 0;
    gfloat alpha = 1.0f;
    gboolean orig_bg = FALSE;
    g_object_get(seg, "gpu-id", &gpu, "width", &w, "height", &h, "batch-size", &bs, "unique-id",
                 &uid, "alpha", &alpha, "original-background", &orig_bg, NULL);
    CHECK(gpu == 1u && w == 64u && h == 48u && bs == 4u && uid == 7u && alpha == 0.0f &&
              orig_bg == TRUE,
          "all nvsegvisual properties roundtrip");

    /* alpha=0.0 is a pixel no-op even with segmentation metadata present. */
    GstBuffer *in = alloc_rgba(32, 32, 50);
    attach_class_map(in, 8, 8, 0, 0, 8, 8, 1);
    GstBuffer *out = push_frame(seg, in, 32, 32);
    if (out) {
        CHECK(px_at(out, 32, 32, 4, 4, 0) == 50, "alpha=0 leaves pixels untouched");
        gst_buffer_unref(out);
    }
    gst_object_unref(seg);

    /* Clamped/negative rect coordinates + zero rect width/height fallback to mask dims +
     * object-level segmentation user meta. */
    seg = make_seg();
    if (!seg)
        return;
    g_object_set(seg, "alpha", 0.75f, "unique-id", 2u, NULL);
    in = alloc_rgba(32, 32, 20);
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->class_id = 3;
    obj->rect_params.left = -2;
    obj->rect_params.top = -2;
    obj->rect_params.width = 0;
    obj->rect_params.height = 0;
    obj->mask_params.width = 8;
    obj->mask_params.height = 8;
    obj->mask_params.threshold = 0.5f;
    obj->mask_params.size = 8 * 8 * sizeof(float);
    obj->mask_params.data = g_new0(float, 64);
    for (int i = 0; i < 64; i++)
        obj->mask_params.data[i] = 1.0f;
    /* Also attach an object-level NvDsInferSegmentationMeta matching unique-id=2. */
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
    NvDsInferSegmentationMeta *sm = g_new0(NvDsInferSegmentationMeta, 1);
    sm->classes = 4;
    sm->width = 4;
    sm->height = 4;
    sm->unique_id = 2;
    sm->class_map = g_new0(gint, 16);
    sm->class_map[0] = 2;
    um->user_meta_data = sm;
    um->base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
    um->base_meta.release_func = release_seg_meta;
    nvds_add_user_meta_to_obj(obj, um);
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    NvDsMeta *m = gst_buffer_add_nvds_meta(in, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    out = push_frame(seg, in, 32, 32);
    if (out) {
        CHECK(px_at(out, 32, 32, 1, 1, 0) != 20 || px_at(out, 32, 32, 1, 1, 1) != 20 ||
                  px_at(out, 32, 32, 1, 1, 2) != 20,
              "clamped negative-origin mask and object segmeta blend cleanly");
        gst_buffer_unref(out);
    }
    gst_object_unref(seg);

    /* alpha=1.0 solid overlay + unique-id mismatch/wildcard + non-seg/empty user metas. */
    seg = make_seg();
    if (seg) {
        g_object_set(seg, "alpha", 1.0f, "unique-id", 5u, NULL);
        in = alloc_rgba(32, 32, 30);
        NvDsBatchMeta *b2 = nvds_create_batch_meta(1);
        NvDsFrameMeta *f2 = nvds_acquire_frame_meta_from_pool(b2);
        nvds_add_frame_meta_to_batch(b2, f2);
        /* 1. Non-segmentation user meta ignored. */
        NvDsUserMeta *u_other = nvds_acquire_user_meta_from_pool(b2);
        u_other->base_meta.meta_type = NVDS_USER_META;
        nvds_add_user_meta_to_frame(f2, u_other);
        /* 2. Zero-dimension segmentation meta ignored. */
        NvDsUserMeta *u_empty = nvds_acquire_user_meta_from_pool(b2);
        NvDsInferSegmentationMeta *sm_empty = g_new0(NvDsInferSegmentationMeta, 1);
        u_empty->user_meta_data = sm_empty;
        u_empty->base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
        u_empty->base_meta.release_func = release_seg_meta;
        nvds_add_user_meta_to_frame(f2, u_empty);
        /* 3. Mismatched unique_id=9 ignored. */
        NvDsUserMeta *u_mis = nvds_acquire_user_meta_from_pool(b2);
        NvDsInferSegmentationMeta *sm_mis = g_new0(NvDsInferSegmentationMeta, 1);
        sm_mis->classes = 2;
        sm_mis->width = 2;
        sm_mis->height = 2;
        sm_mis->unique_id = 9;
        sm_mis->class_map = g_new0(gint, 4);
        sm_mis->class_map[0] = 1;
        u_mis->user_meta_data = sm_mis;
        u_mis->base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
        u_mis->base_meta.release_func = release_seg_meta;
        nvds_add_user_meta_to_frame(f2, u_mis);
        /* 4. Wildcard unique_id=0 matches element unique-id=5 and paints solid class 1 at (0,0)
         * while leaving class 0 background untouched. */
        NvDsUserMeta *u_ok = nvds_acquire_user_meta_from_pool(b2);
        NvDsInferSegmentationMeta *sm_ok = g_new0(NvDsInferSegmentationMeta, 1);
        sm_ok->classes = 2;
        sm_ok->width = 2;
        sm_ok->height = 2;
        sm_ok->unique_id = 0;
        sm_ok->class_map = g_new0(gint, 4);
        sm_ok->class_map[0] = 1;
        sm_ok->class_map[3] = 0;
        u_ok->user_meta_data = sm_ok;
        u_ok->base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
        u_ok->base_meta.release_func = release_seg_meta;
        nvds_add_user_meta_to_frame(f2, u_ok);
        NvDsMeta *m2 = gst_buffer_add_nvds_meta(in, b2, NULL, nvds_batch_meta_copy_func,
                                                nvds_batch_meta_release_func);
        if (m2)
            m2->meta_type = NVDS_BATCH_GST_META;
        out = push_frame(seg, in, 32, 32);
        if (out) {
            CHECK(px_at(out, 32, 32, 2, 2, 0) == 255, "alpha=1.0 solid class-1 red overlay");
            CHECK(px_at(out, 32, 32, 28, 28, 0) == 30, "alpha=1.0 class-0 background unchanged");
            gst_buffer_unref(out);
        }
        gst_object_unref(seg);
    }

    /* NV12 negotiates in passthrough mode without error. */
    seg = make_seg();
    if (seg) {
        GstHarness *h = gst_harness_new_with_element(seg, "sink", "src");
        gst_harness_set_caps_str(h, "video/x-raw,format=NV12,width=32,height=32,framerate=30/1",
                                 "video/x-raw,format=NV12,width=32,height=32,framerate=30/1");
        GstBuffer *nv12 = gst_buffer_new_allocate(NULL, 32 * 32 * 3 / 2, NULL);
        gst_buffer_memset(nv12, 0, 0x20, 32 * 32 * 3 / 2);
        CHECK(gst_harness_push(h, nv12) == GST_FLOW_OK, "NV12 push passthrough");
        GstBuffer *nv12_out = gst_harness_try_pull(h);
        CHECK(nv12_out != NULL, "NV12 pull passthrough");
        if (nv12_out)
            gst_buffer_unref(nv12_out);
        gst_harness_teardown(h);
        gst_object_unref(seg);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvsegvisual_register(NULL), "register nvsegvisual");
    test_factory();
    test_properties_exist();
    test_property_defaults();
    test_passthrough_no_meta();
    test_class_map_overlay();
    test_object_mask_overlay();
    test_edge_masks_properties_and_nv12();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvsegvisual: all checks passed\n");
    return 0;
}
