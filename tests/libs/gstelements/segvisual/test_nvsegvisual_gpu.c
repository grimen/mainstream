/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU extra for nvsegvisual (#186). Dummy host pixels are zeros so a host
 * GstVideoFrame overlay cannot paint the CUDA_DEVICE surface. SKIP without
 * HIP / without CUDA_DEVICE Create. CTest SKIP_REGULAR_EXPRESSION ^SKIP.
 */
#include <stdio.h>
#include <string.h>
#include <math.h>

#include <gst/gst.h>
#include <gst/video/video.h>
#include <gst/check/gstharness.h>

#include "gstnvsegvisual.h"
#include "segvisual_hip.h"
#include "gstnvdsmeta.h"
#include "gstnvdsinfer.h"
#include "nvbufsurface.h"
#include <hip/hip_runtime_api.h>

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

static int fill_black_rgba(NvBufSurface *s)
{
    NvBufSurfaceParams *sp;
    guint8 *p;
    guint i, y;
    if (!s)
        return 0;
    for (i = 0; i < s->batchSize; i++) {
        if (NvBufSurfaceMap(s, (int)i, -1, NVBUF_MAP_WRITE) != 0)
            return 0;
        sp = &s->surfaceList[i];
        p = (guint8 *)sp->mappedAddr.addr[0];
        if (!p) {
            NvBufSurfaceUnMap(s, (int)i, -1);
            return 0;
        }
        for (y = 0; y < sp->planeParams.height[0]; y++)
            memset(p + y * sp->planeParams.pitch[0], 0, sp->planeParams.width[0] * 4);
        NvBufSurfaceUnMap(s, (int)i, -1);
        if (s->memType == NVBUF_MEM_CUDA_DEVICE && NvBufSurfaceSyncForDevice(s, (int)i, -1) != 0)
            return 0;
    }
    return 1;
}

static GstBuffer *make_device_black_batch(guint w, guint h, guint batch_size)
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
    if (NvBufSurfaceCreate(&s, batch_size, &p) != 0)
        return NULL;
    if (s->memType != NVBUF_MEM_CUDA_DEVICE) {
        NvBufSurfaceDestroy(s);
        return NULL;
    }
    s->numFilled = batch_size;
    if (!fill_black_rgba(s)) {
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
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, w, h);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), nvq(), s, surf_free);
    return buf;
}

static GstBuffer *make_device_black(guint w, guint h)
{
    return make_device_black_batch(w, h, 1);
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

static void attach_all_class1(GstBuffer *buf, guint mw, guint mh)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    NvDsUserMeta *um;
    NvDsInferSegmentationMeta *meta;
    guint i;
    nvds_add_frame_meta_to_batch(batch, frame);
    um = nvds_acquire_user_meta_from_pool(batch);
    meta = g_new0(NvDsInferSegmentationMeta, 1);
    meta->classes = 2;
    meta->width = mw;
    meta->height = mh;
    meta->class_map = g_new0(gint, mw * mh);
    for (i = 0; i < mw * mh; i++)
        meta->class_map[i] = 1;
    um->user_meta_data = meta;
    um->base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
    um->base_meta.release_func = release_seg_meta;
    nvds_add_user_meta_to_frame(frame, um);
    {
        NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                               nvds_batch_meta_release_func);
        if (m)
            m->meta_type = NVDS_BATCH_GST_META;
    }
}

static void attach_object_mask(GstBuffer *buf, float rect_width, float rect_height)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    NvDsMeta *m;
    nvds_add_frame_meta_to_batch(batch, frame);
    obj->rect_params.left = 4;
    obj->rect_params.top = 4;
    obj->rect_params.width = rect_width;
    obj->rect_params.height = rect_height;
    obj->class_id = 1;
    obj->mask_params.width = 4;
    obj->mask_params.height = 4;
    obj->mask_params.threshold = 0.5f;
    obj->mask_params.size = 16 * sizeof(float);
    obj->mask_params.data = g_new0(float, 16);
    obj->mask_params.data[0] = 1.0f;
    obj->mask_params.data[1] = 1.0f;
    obj->mask_params.data[4] = 1.0f;
    obj->mask_params.data[5] = 1.0f;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach object mask metadata");
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
}

static void attach_batched_masks(GstBuffer *buf)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(2);
    guint i;
    for (i = 0; i < 2; i++) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        frame->batch_id = i;
        nvds_add_frame_meta_to_batch(batch, frame);
        obj->rect_params.left = 4;
        obj->rect_params.top = 4;
        obj->rect_params.width = 8;
        obj->rect_params.height = 8;
        obj->class_id = 1;
        obj->mask_params.width = 4;
        obj->mask_params.height = 4;
        obj->mask_params.threshold = 0.5f;
        obj->mask_params.size = 16 * sizeof(float);
        obj->mask_params.data = g_new0(float, 16);
        obj->mask_params.data[0] = 1.0f;
        nvds_add_obj_meta_to_frame(frame, obj, NULL);
        NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
        NvDsInferSegmentationMeta *sm = g_new0(NvDsInferSegmentationMeta, 1);
        sm->classes = 3;
        sm->width = 4;
        sm->height = 4;
        sm->class_map = g_new0(gint, 16);
        sm->class_map[15] = (gint)i + 1;
        um->user_meta_data = sm;
        um->base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
        um->base_meta.release_func = release_seg_meta;
        nvds_add_user_meta_to_frame(frame, um);
    }
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    CHECK(m != NULL, "attach batched masks");
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
}

static guint8 surf_ch_at_index(NvBufSurface *s, guint index, gint x, gint y, guint channel)
{
    NvBufSurfaceParams *sp;
    guint8 *p;
    guint8 v = 0;
    if (!s || index >= s->batchSize || NvBufSurfaceMap(s, (int)index, -1, NVBUF_MAP_READ) != 0)
        return 0;
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        (void)NvBufSurfaceSyncForCpu(s, (int)index, -1);
    sp = &s->surfaceList[index];
    p = (guint8 *)sp->mappedAddr.addr[0];
    if (p && x >= 0 && y >= 0 && (guint)x < sp->planeParams.width[0] &&
        (guint)y < sp->planeParams.height[0])
        v = p[y * (gint)sp->planeParams.pitch[0] + x * 4 + channel];
    NvBufSurfaceUnMap(s, (int)index, -1);
    return v;
}

static guint8 surf_r_at_index(NvBufSurface *s, guint index, gint x, gint y)
{
    return surf_ch_at_index(s, index, x, y, 0);
}

static guint8 surf_r_at(NvBufSurface *s, gint x, gint y)
{
    return surf_r_at_index(s, 0, x, y);
}

static void test_device_overlay(void)
{
    GstElement *seg = gst_element_factory_make("nvsegvisual", NULL);
    GstBuffer *in, *out;
    NvBufSurface *s;
    guint64 d2d0;
    char caps[192];
    GstHarness *h;
    CHECK(seg != NULL, "factory");
    if (!seg)
        return;
    g_object_set(seg, "alpha", 1.0f, NULL);
    in = make_device_black(32, 32);
    CHECK(in != NULL, "CUDA_DEVICE black RGBA");
    if (!in) {
        gst_object_unref(seg);
        return;
    }
    attach_all_class1(in, 8, 8);
    d2d0 = gst_nv_segvisual_hip_d2d_count();
    g_snprintf(caps, sizeof(caps), "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1");
    h = gst_harness_new_with_element(seg, "sink", "src");
    gst_harness_set_caps_str(h, caps, caps);
    CHECK(gst_harness_push(h, in) == GST_FLOW_OK, "push device frame");
    out = gst_harness_try_pull(h);
    CHECK(out != NULL, "segvisual output");
    s = out ? gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out), nvq()) : NULL;
    CHECK(s != NULL, "output keeps NvBufSurface");
    if (s) {
        guint8 r = surf_r_at(s, 2, 2);
        CHECK(r > 32, "HIP overlay painted class-1 red on device surface");
    }
    CHECK(gst_nv_segvisual_hip_d2d_count() > d2d0, "HIP overlay path used");
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    gst_object_unref(seg);
}

static void test_device_object_mask(void)
{
    GstElement *seg = gst_element_factory_make("nvsegvisual", NULL);
    GstBuffer *in, *out;
    NvBufSurface *s;
    GstHarness *h;
    guint64 d2d0;
    CHECK(seg != NULL, "mask factory");
    if (!seg)
        return;
    g_object_set(seg, "alpha", 1.0f, NULL);
    in = make_device_black(32, 32);
    CHECK(in != NULL, "mask CUDA_DEVICE frame");
    if (!in) {
        gst_object_unref(seg);
        return;
    }
    attach_object_mask(in, 8, 8);
    d2d0 = gst_nv_segvisual_hip_d2d_count();
    h = gst_harness_new_with_element(seg, "sink", "src");
    gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1",
                             "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1");
    CHECK(gst_harness_push(h, in) == GST_FLOW_OK, "push device object mask");
    out = gst_harness_try_pull(h);
    CHECK(out != NULL, "device object mask output");
    s = out ? gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out), nvq()) : NULL;
    CHECK(s != NULL, "mask output keeps device surface");
    if (s) {
        CHECK(surf_r_at(s, 5, 5) == 255, "mask above threshold painted on device");
        CHECK(surf_r_at(s, 9, 5) == 0, "mask below threshold stays black on device");
        CHECK(surf_r_at(s, 1, 1) == 0, "outside rectangle stays black on device");
        CHECK(s->surfaceList[0].mappedAddr.cudaPtr == NULL,
              "temporary HIP surface mapping released");
    }
    CHECK(gst_nv_segvisual_hip_d2d_count() > d2d0, "mask executed on HIP path");
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    gst_object_unref(seg);
}

static void test_device_mask_edge_rectangles(void)
{
    static const struct {
        float width, height;
        guint8 expected_red;
    } cases[] = {{0.5f, 0.5f, 255}, {NAN, 8.0f, 0}};
    guint i;
    for (i = 0; i < G_N_ELEMENTS(cases); i++) {
        GstElement *seg = gst_element_factory_make("nvsegvisual", NULL);
        GstBuffer *in, *out;
        GstHarness *h;
        NvBufSurface *s;
        CHECK(seg != NULL, "edge mask factory");
        if (!seg)
            return;
        g_object_set(seg, "alpha", 1.0f, NULL);
        in = make_device_black(32, 32);
        CHECK(in != NULL, "edge mask device frame");
        if (!in) {
            gst_object_unref(seg);
            return;
        }
        attach_object_mask(in, cases[i].width, cases[i].height);
        h = gst_harness_new_with_element(seg, "sink", "src");
        gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1",
                                 "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1");
        CHECK(gst_harness_push(h, in) == GST_FLOW_OK, "edge mask push");
        out = gst_harness_try_pull(h);
        CHECK(out != NULL, "edge mask output");
        s = out ? gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out), nvq()) : NULL;
        CHECK(s != NULL, "edge mask device surface");
        if (s)
            CHECK(surf_r_at(s, 5, 5) == cases[i].expected_red,
                  "fractional rectangle follows host fallback; malformed rectangle is ignored");
        if (out)
            gst_buffer_unref(out);
        gst_harness_teardown(h);
        gst_object_unref(seg);
    }
}

static void test_device_batched_masks(void)
{
    GstElement *seg = gst_element_factory_make("nvsegvisual", NULL);
    GstBuffer *in, *out;
    NvBufSurface *s;
    GstHarness *h;
    CHECK(seg != NULL, "batch mask factory");
    if (!seg)
        return;
    g_object_set(seg, "alpha", 1.0f, "batch-size", 2u, NULL);
    in = make_device_black_batch(32, 32, 2);
    CHECK(in != NULL, "batched CUDA_DEVICE frame");
    if (!in) {
        gst_object_unref(seg);
        return;
    }
    attach_batched_masks(in);
    h = gst_harness_new_with_element(seg, "sink", "src");
    gst_harness_set_caps_str(h, "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1",
                             "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1");
    CHECK(gst_harness_push(h, in) == GST_FLOW_OK, "push batched masks");
    out = gst_harness_try_pull(h);
    CHECK(out != NULL, "batched mask output");
    s = out ? gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(out), nvq()) : NULL;
    CHECK(s != NULL, "batched mask surface");
    if (s) {
        CHECK(surf_r_at_index(s, 0, 4, 4) == 255, "batch frame 0 mask painted surface 0");
        CHECK(surf_r_at_index(s, 1, 4, 4) == 255, "batch frame 1 mask painted surface 1");
        CHECK(surf_r_at_index(s, 1, 8, 8) == 0, "batch frame 1 threshold preserved");
        CHECK(surf_r_at_index(s, 0, 26, 26) == 255, "batch frame 0 segmentation painted surface 0");
        CHECK(surf_ch_at_index(s, 1, 26, 26, 1) == 255,
              "batch frame 1 segmentation painted surface 1 in its own class color");
    }
    if (out)
        gst_buffer_unref(out);
    gst_harness_teardown(h);
    gst_object_unref(seg);
}

int main(int argc, char **argv)
{
    GstBuffer *probe;
    hipDeviceProp_t prop;
    int device = 0;
    gst_init(&argc, &argv);
    if (!gst_nv_segvisual_hip_available()) {
        printf("SKIP no HIP device\n");
        return 0;
    }
    if (hipGetDevice(&device) == hipSuccess && hipGetDeviceProperties(&prop, device) == hipSuccess)
        printf("HIP device %d: %s (%s)\n", device, prop.name, prop.gcnArchName);
    CHECK(gst_nvsegvisual_register(NULL), "register");
    probe = make_device_black(16, 16);
    if (!probe) {
        printf("SKIP CUDA_DEVICE NvBufSurfaceCreate failed\n");
        return 0;
    }
    gst_buffer_unref(probe);
    test_device_overlay();
    test_device_object_mask();
    test_device_mask_edge_rectangles();
    test_device_batched_masks();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvsegvisual_gpu: all checks passed\n");
    return 0;
}
