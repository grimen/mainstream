/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract fault-injection & edge-case tests for src/libs/gstelements/segvisual.
 */
#define _GNU_SOURCE
#include <assert.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/gstvideofilter.h>
#include <gst/video/video.h>

#include "gstnvdsinfer.h"
#include "gstnvdsmeta.h"
#include "gstnvsegvisual.h"
#include "nvbufsurface.h"
#include "segvisual_hip.h"

/* ---- Linker --wrap hooks ---- */

static int g_fail_hip_overlay = 0;
static int g_fail_hip_mask = 0;

extern gboolean __real_gst_nv_segvisual_hip_overlay(NvBufSurface *surf, guint index,
                                                    const gint *class_map, guint mw, guint mh,
                                                    guint8 alpha);
gboolean __wrap_gst_nv_segvisual_hip_overlay(NvBufSurface *surf, guint index, const gint *class_map,
                                             guint mw, guint mh, guint8 alpha)
{
    if (g_fail_hip_overlay > 0 && --g_fail_hip_overlay == 0)
        return FALSE;
    return __real_gst_nv_segvisual_hip_overlay(surf, index, class_map, mw, mh, alpha);
}

extern gboolean __real_gst_nv_segvisual_hip_overlay_mask(NvBufSurface *surf, guint index,
                                                         const NvOSD_MaskParams *mp,
                                                         const NvOSD_RectParams *rect,
                                                         gint class_id, guint8 alpha);
gboolean __wrap_gst_nv_segvisual_hip_overlay_mask(NvBufSurface *surf, guint index,
                                                  const NvOSD_MaskParams *mp,
                                                  const NvOSD_RectParams *rect, gint class_id,
                                                  guint8 alpha)
{
    if (g_fail_hip_mask > 0 && --g_fail_hip_mask == 0)
        return FALSE;
    return __real_gst_nv_segvisual_hip_overlay_mask(surf, index, mp, rect, class_id, alpha);
}

/* ---- 1. plugin.c ---- */

static void test_plugin_so_load(void)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        gst_init(NULL, NULL);
        void *h = dlopen(SEGVIS_PLUGIN_SO, RTLD_NOW | RTLD_LOCAL);
        if (!h) {
            fprintf(stderr, "dlopen(%s) failed: %s\n", SEGVIS_PLUGIN_SO, dlerror());
            exit(2);
        }
        typedef const GstPluginDesc *(*GetDescFn)(void);
        typedef void (*RegFn)(void);
        GetDescFn get_desc = (GetDescFn)dlsym(h, "gst_plugin_nvsegvisual_get_desc");
        RegFn reg_fn = (RegFn)dlsym(h, "gst_plugin_nvsegvisual_register");
        assert(get_desc && get_desc()->name);
        assert(reg_fn);
        reg_fn();
        dlclose(h);
        exit(0);
    }
    int status = 0;
    assert(waitpid(pid, &status, 0) == pid);
    assert(WIFEXITED(status) && WEXITSTATUS(status) == 0);
}

static GstBuffer *make_rgba_buf(gint w, gint h, NvDsBatchMeta *bm)
{
    GstVideoInfo vi;
    gst_video_info_set_format(&vi, GST_VIDEO_FORMAT_RGBA, w, h);
    GstBuffer *b = gst_buffer_new_allocate(NULL, vi.size, NULL);
    gst_buffer_memset(b, 0, 0x20, vi.size);
    if (bm) {
        NvDsMeta *m = gst_buffer_add_nvds_meta(b, bm, NULL, nvds_batch_meta_copy_func,
                                               nvds_batch_meta_release_func);
        m->meta_type = NVDS_BATCH_GST_META;
    }
    return b;
}

static void test_segvisual_faults(void)
{
    GstElement *el = gst_element_factory_make("nvsegvisual", "sv_f");
    assert(el != NULL);
    GstVideoFilterClass *vfc = GST_VIDEO_FILTER_GET_CLASS(el);
    GObjectClass *oc = G_OBJECT_GET_CLASS(el);

    /* Properties: original-background get (444-446) + invalid prop IDs (415-417, 447-449) */
    gboolean ob = FALSE;
    g_object_set(el, "original-background", TRUE, NULL);
    g_object_get(el, "original-background", &ob, NULL);
    assert(ob == TRUE);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    GParamSpec *ps = g_param_spec_uint("dummy", "d", "d", 0, 10, 0, G_PARAM_READWRITE);
    oc->set_property(G_OBJECT(el), 9999, &v, ps);
    oc->get_property(G_OBJECT(el), 9999, &v, ps);
    g_param_spec_unref(ps);
    g_value_unset(&v);

    /* set_info rejection (381): mismatched formats or unsupported format */
    GstVideoInfo vi_rgba, vi_nv12, vi_i420;
    gst_video_info_set_format(&vi_rgba, GST_VIDEO_FORMAT_RGBA, 8, 8);
    gst_video_info_set_format(&vi_nv12, GST_VIDEO_FORMAT_NV12, 8, 8);
    gst_video_info_set_format(&vi_i420, GST_VIDEO_FORMAT_I420, 8, 8);
    assert(!vfc->set_info(GST_VIDEO_FILTER(el), NULL, &vi_rgba, NULL, &vi_nv12));
    assert(!vfc->set_info(GST_VIDEO_FILTER(el), NULL, &vi_i420, NULL, &vi_i420));
    assert(vfc->set_info(GST_VIDEO_FILTER(el), NULL, &vi_rgba, NULL, &vi_rgba));

    /* transform_frame_ip: NV12 safety net (351) + alpha=0 (85) */
    {
        NvDsBatchMeta *bm = nvds_create_batch_meta(1);
        GstBuffer *nv12b = gst_buffer_new_allocate(NULL, vi_nv12.size, NULL);
        NvDsMeta *m = gst_buffer_add_nvds_meta(nv12b, bm, NULL, nvds_batch_meta_copy_func,
                                               nvds_batch_meta_release_func);
        m->meta_type = NVDS_BATCH_GST_META;
        GstVideoFrame vf;
        assert(gst_video_frame_map(&vf, &vi_nv12, nv12b, GST_MAP_READWRITE));
        /* alpha=0.0f -> hits 85 */
        g_object_set(el, "alpha", 0.0f, NULL);
        assert(vfc->transform_frame_ip(GST_VIDEO_FILTER(el), &vf) == GST_FLOW_OK);
        /* alpha=1.0f on NV12 -> hits 351 */
        g_object_set(el, "alpha", 1.0f, NULL);
        assert(vfc->transform_frame_ip(GST_VIDEO_FILTER(el), &vf) == GST_FLOW_OK);
        gst_video_frame_unmap(&vf);
        gst_buffer_unref(nv12b);
    }

    /* Host path: alpha=1.0f (blend_chan a==255: 113-114), unique_id filtering (131-133, 142, 145,
     * 147), NULL fm (161, 297), NULL obj (168), segmeta on obj (171), invalid mask (239),
     * rw/rh<=0 (252, 254), x0/y0<0 (258, 260) */
    {
        gint cmap[4] = {1, 2, 0, 3};
        float mdata[4] = {0.9f, 0.1f, 0.9f, 0.9f};
        NvDsInferSegmentationMeta bad_seg = {0};
        NvDsInferSegmentationMeta wrong_uid_seg = {0};
        wrong_uid_seg.unique_id = 7;
        wrong_uid_seg.width = 2;
        wrong_uid_seg.height = 2;
        wrong_uid_seg.class_map = cmap;
        NvDsInferSegmentationMeta zero_uid_seg = {0};
        zero_uid_seg.unique_id = 0; /* matches via meta_uid==0 (131-132) */
        zero_uid_seg.width = 2;
        zero_uid_seg.height = 2;
        zero_uid_seg.class_map = cmap;

        NvDsBatchMeta *bm = nvds_create_batch_meta(2);
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->batch_id = 0;
        /* Non-seg user meta (142), invalid seg meta (145), wrong unique_id (147) */
        NvDsUserMeta *u0 = nvds_acquire_user_meta_from_pool(bm);
        u0->base_meta.meta_type = (NvDsMetaType)(NVDS_START_USER_META + 1);
        nvds_add_user_meta_to_frame(fm, u0);
        NvDsUserMeta *u1 = nvds_acquire_user_meta_from_pool(bm);
        u1->base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
        u1->user_meta_data = &bad_seg;
        nvds_add_user_meta_to_frame(fm, u1);
        NvDsUserMeta *u2 = nvds_acquire_user_meta_from_pool(bm);
        u2->base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
        u2->user_meta_data = &wrong_uid_seg;
        nvds_add_user_meta_to_frame(fm, u2);

        /* Object list: NULL obj (168), obj0 with invalid mask (239) + obj segmeta (171),
         * obj1 with valid mask & rw=0, rh=0, left=-2, top=-2 (252, 254, 258, 260) */
        NvDsObjectMeta *o0 = nvds_acquire_obj_meta_from_pool(bm);
        NvDsUserMeta *uo = nvds_acquire_user_meta_from_pool(bm);
        uo->base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
        uo->user_meta_data = &zero_uid_seg;
        nvds_add_user_meta_to_obj(o0, uo);
        nvds_add_obj_meta_to_frame(fm, o0, NULL);

        NvDsObjectMeta *o1 = nvds_acquire_obj_meta_from_pool(bm);
        o1->class_id = 2;
        o1->rect_params.left = -2.0f;
        o1->rect_params.top = -2.0f;
        o1->rect_params.width = 0.0f;
        o1->rect_params.height = 0.0f;
        o1->mask_params.data = mdata;
        o1->mask_params.width = 2;
        o1->mask_params.height = 2;
        o1->mask_params.size = sizeof(mdata);
        o1->mask_params.threshold = 0.5f;
        nvds_add_obj_meta_to_frame(fm, o1, NULL);

        nvds_add_frame_meta_to_batch(bm, fm);
        /* Temporarily prepend NULL list nodes (without disturbing pool-owned lists) */
        GList null_fm_node = {NULL, bm->frame_meta_list, NULL};
        GList null_obj_node = {NULL, fm->obj_meta_list, NULL};
        bm->frame_meta_list = &null_fm_node;
        fm->obj_meta_list = &null_obj_node;

        GstBuffer *b = make_rgba_buf(8, 8, bm);
        GstVideoFrame vf;
        assert(gst_video_frame_map(&vf, &vi_rgba, b, GST_MAP_READWRITE));
        g_object_set(el, "unique-id", 5u, "alpha", 1.0f, NULL);
        assert(vfc->transform_frame_ip(GST_VIDEO_FILTER(el), &vf) == GST_FLOW_OK);
        bm->frame_meta_list = null_fm_node.next;
        fm->obj_meta_list = null_obj_node.next;
        o1->mask_params.data = NULL;
        gst_video_frame_unmap(&vf);
        gst_buffer_unref(b);
    }

    /* CUDA_DEVICE path: fm->batch_id >= numFilled (356), segmeta on obj (316), NULL obj in
     * overlay_obj_masks_hip -> valid_mask(NULL) (219), hip_overlay fail (361), hip_mask fail
     * (330, 361) */
    {
        gint cmap[4] = {1, 2, 0, 3};
        float mdata[4] = {0.9f, 0.9f, 0.9f, 0.9f};
        NvDsInferSegmentationMeta obj_seg = {0};
        obj_seg.unique_id = 5;
        obj_seg.width = 2;
        obj_seg.height = 2;
        obj_seg.class_map = cmap;

        NvBufSurface *surf = NULL;
        NvBufSurfaceCreateParams cp = {0};
        cp.width = 8;
        cp.height = 8;
        cp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
        cp.layout = NVBUF_LAYOUT_PITCH;
        cp.memType = NVBUF_MEM_SYSTEM;
        assert(NvBufSurfaceCreate(&surf, 1, &cp) == 0);
        surf->numFilled = 1;
        surf->memType = NVBUF_MEM_CUDA_DEVICE; /* route through HIP branch */

        NvDsBatchMeta *bm = nvds_create_batch_meta(2);
        NvDsFrameMeta *fm_oob = nvds_acquire_frame_meta_from_pool(bm);
        fm_oob->batch_id = 9; /* >= numFilled -> 356 */
        nvds_add_frame_meta_to_batch(bm, fm_oob);

        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->batch_id = 0;
        NvDsObjectMeta *o0 = nvds_acquire_obj_meta_from_pool(bm);
        o0->class_id = 1;
        o0->rect_params.left = 0;
        o0->rect_params.top = 0;
        o0->rect_params.width = 4;
        o0->rect_params.height = 4;
        o0->mask_params.data = mdata;
        o0->mask_params.width = 2;
        o0->mask_params.height = 2;
        o0->mask_params.size = sizeof(mdata);
        o0->mask_params.threshold = 0.5f;
        NvDsUserMeta *uo = nvds_acquire_user_meta_from_pool(bm);
        uo->base_meta.meta_type = NVDSINFER_SEGMENTATION_META;
        uo->user_meta_data = &obj_seg;
        nvds_add_user_meta_to_obj(o0, uo);
        nvds_add_obj_meta_to_frame(fm, o0, NULL);
        nvds_add_frame_meta_to_batch(bm, fm);

        GList null_obj_node = {NULL, fm->obj_meta_list, NULL};
        fm->obj_meta_list = &null_obj_node;

        GstBuffer *b = make_rgba_buf(8, 8, bm);
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(b),
                                  g_quark_from_static_string("nvbufsurface"), surf, NULL);
        GstVideoFrame vf;
        assert(gst_video_frame_map(&vf, &vi_rgba, b, GST_MAP_READWRITE));
        g_object_set(el, "unique-id", 5u, "alpha", 0.5f, NULL);

        /* 1. hip_overlay fail -> 316, 361 */
        g_fail_hip_overlay = 1;
        assert(vfc->transform_frame_ip(GST_VIDEO_FILTER(el), &vf) == GST_FLOW_ERROR);

        /* 2. Remove obj segmeta so hip_overlay isn't called; fail hip_overlay_mask -> 219,330,361
         */
        fm->obj_meta_list = null_obj_node.next;
        nvds_remove_user_meta_from_object(o0, uo);
        fm->obj_meta_list = &null_obj_node;
        g_fail_hip_mask = 1;
        assert(vfc->transform_frame_ip(GST_VIDEO_FILTER(el), &vf) == GST_FLOW_ERROR);

        fm->obj_meta_list = null_obj_node.next;
        o0->mask_params.data = NULL;
        gst_video_frame_unmap(&vf);
        gst_buffer_unref(b);
        surf->memType = NVBUF_MEM_SYSTEM;
        NvBufSurfaceDestroy(surf);
    }

    gst_object_unref(el);
}

int main(int argc, char **argv)
{
    test_plugin_so_load();

    gst_init(&argc, &argv);
    assert(gst_nvsegvisual_register(NULL));
    test_segvisual_faults();

    printf("test_nvsegvisual_faults: ALL PASS\n");
    return 0;
}
