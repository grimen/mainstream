/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection and edge-case contract tests for nvdspreprocess:
 * - preprocess_roi.h float_at_most rounding & pos>=e clamping
 * - preprocess_tensor.cpp host fallback (with hip_available wrapped to 0):
 *   NV12/RGBA, clampu8 <0/>255, letterbox symmetric & asymmetric, gray/BGR/RGB,
 *   NCHW/NHWC, try_roi_gather_rgba success & every error branch, custom_lib host
 *   memcpy + N>live padding, non-FP32 host conversion & malloc OOM, plus HIP
 *   error injection on copy_preprocess_um / roi_to_tensor / copy_to_host /
 *   copy_to_device / typed conversion
 * - preprocess_sequence.cpp open/close/push error paths, device/host/GstVideoFrame
 *   loaders (NV12, RGBA, unsupported), lockstep mismatch & submit failure, and
 *   sample_rgb boundary clamping.
 */
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvds_roi_meta.h"
#include "nvdsmeta.h"
#include "preprocess_cfg.h"
#include "preprocess_hip.h"
#include "preprocess_roi.h"
#include "preprocess_sequence.h"
#include "preprocess_tensor.h"
#include "nvds_roi_gather.h"

#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <string>
#include <unistd.h>
#include <vector>

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_hide_hip = 0;
static int g_fail_hip_select_at = 0;
static int g_fail_hip_alloc_at = 0;
static int g_fail_hip_copy_dev = 0;
static int g_fail_hip_copy_d2h_at = 0;
static int g_fail_hip_copy_h2d_at = 0;
static int g_fail_hip_roi = 0;
static int g_fail_surf_create_at = 0;
static int g_fail_surf_map_at = 0;
static int g_fail_roi_gather = 0;
static int g_fail_acq_user_meta = 0;
static int g_fail_acq_frame_meta = 0;
static size_t g_fail_malloc_sz = 0;

extern "C" {

int __real_nvdspreprocess_hip_available(void);
int __wrap_nvdspreprocess_hip_available(void)
{
    if (g_hide_hip)
        return 0;
    return __real_nvdspreprocess_hip_available();
}

int __real_nvdspreprocess_hip_select_device(uint32_t gpu_id);
int __wrap_nvdspreprocess_hip_select_device(uint32_t gpu_id)
{
    if (g_fail_hip_select_at > 0 && --g_fail_hip_select_at == 0)
        return -1;
    return __real_nvdspreprocess_hip_select_device(gpu_id);
}

int __real_nvdspreprocess_hip_alloc(void **ptr, uint64_t bytes);
int __wrap_nvdspreprocess_hip_alloc(void **ptr, uint64_t bytes)
{
    if (g_fail_hip_alloc_at > 0 && --g_fail_hip_alloc_at == 0)
        return -1;
    return __real_nvdspreprocess_hip_alloc(ptr, bytes);
}

int __real_nvdspreprocess_hip_copy_device(void *dst, const void *src, uint64_t bytes);
int __wrap_nvdspreprocess_hip_copy_device(void *dst, const void *src, uint64_t bytes)
{
    if (g_fail_hip_copy_dev) {
        g_fail_hip_copy_dev = 0;
        return -1;
    }
    return __real_nvdspreprocess_hip_copy_device(dst, src, bytes);
}

int __real_nvdspreprocess_hip_copy_to_host(void *dst, const void *src, uint64_t bytes);
int __wrap_nvdspreprocess_hip_copy_to_host(void *dst, const void *src, uint64_t bytes)
{
    if (g_fail_hip_copy_d2h_at > 0 && --g_fail_hip_copy_d2h_at == 0)
        return -1;
    return __real_nvdspreprocess_hip_copy_to_host(dst, src, bytes);
}

int __real_nvdspreprocess_hip_copy_to_device(void *dst, const void *src, uint64_t bytes);
int __wrap_nvdspreprocess_hip_copy_to_device(void *dst, const void *src, uint64_t bytes)
{
    if (g_fail_hip_copy_h2d_at > 0 && --g_fail_hip_copy_h2d_at == 0)
        return -1;
    return __real_nvdspreprocess_hip_copy_to_device(dst, src, bytes);
}

int __real_nvdspreprocess_hip_roi_to_tensor(const NvDsPreprocessHipJob *job);
int __wrap_nvdspreprocess_hip_roi_to_tensor(const NvDsPreprocessHipJob *job)
{
    if (g_fail_hip_roi) {
        g_fail_hip_roi = 0;
        return -1;
    }
    return __real_nvdspreprocess_hip_roi_to_tensor(job);
}

int __real_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params);
int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batchSize,
                              NvBufSurfaceCreateParams *params)
{
    if (g_fail_surf_create_at > 0 && --g_fail_surf_create_at == 0)
        return -1;
    return __real_NvBufSurfaceCreate(surf, batchSize, params);
}

int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (g_fail_surf_map_at > 0 && --g_fail_surf_map_at == 0)
        return -1;
    return __real_NvBufSurfaceMap(surf, index, plane, type);
}

int __real_nvds_roi_gather(NvBufSurface *src, uint32_t batch_idx, const NvDsRoiBox *rois,
                           uint32_t n_rois, NvBufSurface *dst, int keep_aspect);
int __wrap_nvds_roi_gather(NvBufSurface *src, uint32_t batch_idx, const NvDsRoiBox *rois,
                           uint32_t n_rois, NvBufSurface *dst, int keep_aspect)
{
    if (g_fail_roi_gather) {
        g_fail_roi_gather = 0;
        return -1;
    }
    return __real_nvds_roi_gather(src, batch_idx, rois, n_rois, dst, keep_aspect);
}

NvDsUserMeta *__real_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsUserMeta *__wrap_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_fail_acq_user_meta) {
        g_fail_acq_user_meta = 0;
        return NULL;
    }
    return __real_nvds_acquire_user_meta_from_pool(batch_meta);
}

NvDsFrameMeta *__real_nvds_acquire_frame_meta_from_pool(NvDsBatchMeta *batch_meta);
NvDsFrameMeta *__wrap_nvds_acquire_frame_meta_from_pool(NvDsBatchMeta *batch_meta)
{
    if (g_fail_acq_frame_meta) {
        g_fail_acq_frame_meta = 0;
        return NULL;
    }
    return __real_nvds_acquire_frame_meta_from_pool(batch_meta);
}

void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size)
{
    if (g_fail_malloc_sz > 0 && size == g_fail_malloc_sz) {
        g_fail_malloc_sz = 0;
        return NULL;
    }
    return __real_malloc(size);
}

}  // extern "C"

static GstBuffer *make_frame_buf(GstVideoFormat fmt, int w, int h, GstVideoInfo *info,
                                 GstVideoFrame *vf)
{
    gst_video_info_set_format(info, fmt, (guint)w, (guint)h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(info), NULL);
    CHECK(gst_video_frame_map(vf, info, buf, GST_MAP_READWRITE), "map video frame");
    if (fmt == GST_VIDEO_FORMAT_NV12) {
        guint8 *y = (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(vf, 0);
        guint8 *uv = (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(vf, 1);
        int ys = (int)GST_VIDEO_FRAME_PLANE_STRIDE(vf, 0);
        int uvs = (int)GST_VIDEO_FRAME_PLANE_STRIDE(vf, 1);
        for (int row = 0; row < h; row++)
            memset(y + row * ys, (row & 1) ? 255 : 0, (size_t)w);
        for (int row = 0; row < h / 2; row++)
            memset(uv + row * uvs, 255, (size_t)w);
    }
    else {
        guint8 *p = (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(vf, 0);
        memset(p, 0x80, GST_VIDEO_INFO_SIZE(info));
    }
    return buf;
}

static NvDsPreprocessCfg base_cfg(int N, int C, int H, int W)
{
    NvDsPreprocessCfg cfg{};
    cfg.enable = true;
    cfg.unique_id = 1;
    cfg.network_input_shape = {N, C, H, W};
    cfg.network_input_order = 0;  /* NCHW */
    cfg.network_color_format = 0; /* RGB */
    cfg.tensor_data_type = NvDsDataType_FP32;
    cfg.tensor_name = "input";
    cfg.pixel_norm = 1.f / 255.f;
    NvDsPreprocessGroup g{};
    g.src_ids = {0};
    g.process_on_roi = TRUE;
    g.rois.push_back({0, {{2.f, 2.f, 12.f, 12.f}}});
    cfg.groups.push_back(g);
    return cfg;
}

static void test_roi_header_edges(void)
{
    /* float_at_most(16777219): (float)16777219 rounds UP to 16777220.f -> hits line 19!
     * pos >= e -> hits line 33! */
    float f = float_at_most(16777219);
    CHECK(f <= 16777219.0f, "float_at_most rounds down above 2^24 (19)");
    NvDsPreprocessRoi r{500.f, 500.f, 10.f, 10.f};
    clamp_roi(&r, 32, 32);
    CHECK(r.left == 31.f && r.width == 1.f, "clamp_roi pos >= e clamped (33)");
}

static std::string write_custom_cfg(void)
{
    char tmpl[] = "/tmp/prep_fault_cfg_XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd >= 0) {
        const char *body = "[property]\npixel-normalization-factor=0.003921568\n";
        (void)write(fd, body, strlen(body));
        close(fd);
    }
    return std::string(tmpl);
}

static void test_tensor_host_and_hip_faults(void)
{
    GstVideoInfo info;
    GstVideoFrame vf;
    guint meta_id = 1;
    std::string cfg_file = write_custom_cfg();

    /* 1. Force host path via g_hide_hip = 1 to cover ALL of host_fill_roi, host_sample_nv12,
     *    clampu8 (<0 and >255), try_roi_gather_rgba (success + all error branches), letterbox
     *    (symmetric & asymmetric), gray / BGR / RGB, NCHW / NHWC, custom_lib host memcpy +
     *    N > live padding, and FP16 host conversion + malloc OOM. */
    g_hide_hip = 1;

    /* 1a: RGBA + roi_gather happy path + roi_gather failure cascade (create1, create2, map1,
     *     nvds_roi_gather, map2, safe_extents false, roi*W > INT_MAX). */
    GstBuffer *buf = make_frame_buf(GST_VIDEO_FORMAT_RGBA, 16, 16, &info, &vf);
    NvDsPreprocessCfg cfg = base_cfg(2, 3, 8, 8);
    {
        NvDsBatchMeta *bm = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        fm->source_id = 0;
        fm->batch_id = 0;
        nvds_add_frame_meta_to_batch(bm, fm);
        CHECK(nvdspreprocess_attach_tensor(buf, bm, &vf, &cfg, 0, &meta_id),
              "host RGBA roi_gather happy path");
        /* Test copy_preprocess_um NULL user_meta_data guard (630). */
        if (bm->batch_user_meta_list) {
            NvDsUserMeta *um = (NvDsUserMeta *)bm->batch_user_meta_list->data;
            NvDsUserMeta fake = *um;
            fake.user_meta_data = nullptr;
            CHECK(um->base_meta.copy_func(&fake, nullptr) == nullptr,
                  "copy_preprocess_um NULL guard (630)");
        }
        nvds_destroy_batch_meta(bm);
    }

    /* Trigger every try_roi_gather_rgba failure branch (falls through to host_fill_roi). */
    const int fail_cases[5] = {1, 2, 3, 4, 5};
    for (int fc : fail_cases) {
        NvDsBatchMeta *bm = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        nvds_add_frame_meta_to_batch(bm, fm);
        if (fc == 1)
            g_fail_surf_create_at = 1;
        else if (fc == 2)
            g_fail_surf_create_at = 2;
        else if (fc == 3)
            g_fail_surf_map_at = 1;
        else if (fc == 4)
            g_fail_roi_gather = 1;
        else if (fc == 5)
            g_fail_surf_map_at = 2;
        CHECK(nvdspreprocess_attach_tensor(buf, bm, &vf, &cfg, 0, &meta_id),
              "try_roi_gather_rgba fault falls back to host_fill_roi");
        g_fail_surf_create_at = 0;
        g_fail_surf_map_at = 0;
        g_fail_roi_gather = 0;
        nvds_destroy_batch_meta(bm);
    }

    /* Host modes: maintain_aspect (sym & asym), BGR, GRAY, NHWC, custom_lib + N > live + FP16,
     * and host malloc failures (919-921, 1043-1046). */
    {
        NvDsPreprocessCfg c2 = base_cfg(2, 3, 8, 12);
        c2.network_input_shape = {2, 8, 12, 3}; /* NHWC: {N, H, W, C} */
        c2.maintain_aspect_ratio = true;
        c2.symmetric_padding = true;
        c2.network_color_format = 1; /* BGR */
        c2.network_input_order = 1;  /* NHWC */
        c2.custom_lib_path = CUSTOM2D_LIB;
        c2.config_path = cfg_file;
        c2.tensor_data_type = NvDsDataType_FP16;
        c2.target_unique_ids = {1, 2};
        NvDsBatchMeta *bm = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        nvds_add_frame_meta_to_batch(bm, fm);
        CHECK(nvdspreprocess_attach_tensor(buf, bm, &vf, &c2, 0, &meta_id),
              "host BGR NHWC sym-letterbox custom_lib FP16");
        nvds_destroy_batch_meta(bm);

        /* Host malloc OOM on float buffer (919-921) & on typed buffer (1043-1046). */
        bm = nvds_create_batch_meta(1);
        fm = nvds_acquire_frame_meta_from_pool(bm);
        nvds_add_frame_meta_to_batch(bm, fm);
        g_fail_malloc_sz = (size_t)2 * 3 * 8 * 12 * sizeof(float);
        CHECK(!nvdspreprocess_attach_tensor(buf, bm, &vf, &c2, 0, &meta_id),
              "host float malloc OOM fails (919-921)");
        g_fail_malloc_sz = 0;

        g_fail_malloc_sz = (size_t)2 * 3 * 8 * 12 * 2; /* FP16 bytes */
        CHECK(!nvdspreprocess_attach_tensor(buf, bm, &vf, &c2, 0, &meta_id),
              "host typed malloc OOM fails (1043-1046)");
        g_fail_malloc_sz = 0;
        nvds_destroy_batch_meta(bm);

        /* Host GRAY + asymmetric letterbox. */
        c2.custom_lib_path.clear();
        c2.tensor_data_type = NvDsDataType_FP32;
        c2.symmetric_padding = false;
        c2.network_color_format = 2;            /* GRAY */
        c2.network_input_shape = {1, 8, 12, 1}; /* NHWC: {N, H, W, C} */
        bm = nvds_create_batch_meta(1);
        fm = nvds_acquire_frame_meta_from_pool(bm);
        nvds_add_frame_meta_to_batch(bm, fm);
        CHECK(nvdspreprocess_attach_tensor(buf, bm, &vf, &c2, 0, &meta_id),
              "host GRAY asymmetric letterbox");
        nvds_destroy_batch_meta(bm);
    }

    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);

    /* 1b: Host NV12 (covers host_sample_nv12 & clampu8 <0 and >255!). */
    GstBuffer *nvbuf = make_frame_buf(GST_VIDEO_FORMAT_NV12, 16, 16, &info, &vf);
    {
        NvDsPreprocessCfg cnv = base_cfg(1, 3, 8, 8);
        NvDsBatchMeta *bm = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        nvds_add_frame_meta_to_batch(bm, fm);
        CHECK(nvdspreprocess_attach_tensor(nvbuf, bm, &vf, &cnv, 0, &meta_id),
              "host NV12 fill covers clampu8 <0 and >255");
        nvds_destroy_batch_meta(bm);
    }
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(nvbuf);

    /* 1c: to_integer<T> non-finite (NAN) for all 6 integer dtypes (line 116 x6), plus
     *     attach_sequence_meta acquire_user_meta NULL fail (1135-1136), plus safe_extents. */
    {
        const int int_dtypes[6] = {NvDsDataType_UINT8, NvDsDataType_INT8,  NvDsDataType_UINT32,
                                   NvDsDataType_INT32, NvDsDataType_INT64, NvDsDataType_UINT64};
        GstBuffer *ibuf = make_frame_buf(GST_VIDEO_FORMAT_RGBA, 16, 16, &info, &vf);
        for (int dt : int_dtypes) {
            NvDsPreprocessCfg ci = base_cfg(1, 3, 4, 4);
            ci.tensor_data_type = dt;
            ci.pixel_norm = 1.f;
            ci.offsets[0] = NAN;
            NvDsBatchMeta *bm = nvds_create_batch_meta(1);
            NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
            nvds_add_frame_meta_to_batch(bm, fm);
            CHECK(nvdspreprocess_attach_tensor(ibuf, bm, &vf, &ci, 0, &meta_id),
                  "non-finite offset triggers to_integer !isfinite (116)");
            nvds_destroy_batch_meta(bm);
        }
        gst_video_frame_unmap(&vf);
        gst_buffer_unref(ibuf);

        NvDsBatchMeta *bm = nvds_create_batch_meta(1);
        NvDsRoiMeta rm{};
        g_fail_acq_user_meta = 1;
        CHECK(!nvdspreprocess_publish_rois(bm, &cfg, &rm, 1),
              "publish_rois acquire_user_meta fail (1135-1136)");
        nvds_destroy_batch_meta(bm);
    }

    CHECK(!nvdspreprocess_roi_gather_safe_extents(0, 10, 8, 8), "safe_extents zero fails");
    CHECK(!nvdspreprocess_roi_gather_safe_extents(UINT32_MAX / 2, 1, 8, 8),
          "safe_extents overflow fails");

    g_hide_hip = 0;

    /* 2. HIP error injection in preprocess_tensor.cpp when HIP is available:
     *    copy_preprocess_um device alloc fail (645-649), roi_to_tensor fail (900-907),
     *    on_device view cannot fall back to host (912-915), custom_lib d2h/h2d fail (950-955,
     *    988-990), typed conversion d2h/h2d fail (1018-1020, 1033-1036). */
    if (__real_nvdspreprocess_hip_available()) {
        GstBuffer *gbuf = make_frame_buf(GST_VIDEO_FORMAT_RGBA, 16, 16, &info, &vf);
        NvDsPreprocessCfg cg = base_cfg(1, 3, 8, 8);
        cg.custom_lib_path = CUSTOM2D_LIB;
        cg.config_path = cfg_file;
        cg.tensor_data_type = NvDsDataType_FP16;

        /* 2a: roi_to_tensor fail -> falls back to host (900-907). */
        NvDsBatchMeta *bm = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
        nvds_add_frame_meta_to_batch(bm, fm);
        g_fail_hip_roi = 1;
        CHECK(nvdspreprocess_attach_tensor(gbuf, bm, &vf, &cg, 0, &meta_id),
              "roi_to_tensor fail falls back to host (900-907)");
        nvds_destroy_batch_meta(bm);

        /* 2b: custom_lib D2H fail (950-955) & H2D fail (988-990). */
        bm = nvds_create_batch_meta(1);
        fm = nvds_acquire_frame_meta_from_pool(bm);
        nvds_add_frame_meta_to_batch(bm, fm);
        g_fail_hip_copy_d2h_at = 1;
        CHECK(!nvdspreprocess_attach_tensor(gbuf, bm, &vf, &cg, 0, &meta_id),
              "custom_lib D2H fail (950-955)");
        g_fail_hip_copy_h2d_at = 1;
        CHECK(!nvdspreprocess_attach_tensor(gbuf, bm, &vf, &cg, 0, &meta_id),
              "custom_lib H2D fail (988-990)");
        nvds_destroy_batch_meta(bm);

        /* 2c: typed FP16 conversion D2H fail (1018-1020) & alloc/H2D fail (1033-1036). */
        cg.custom_lib_path.clear();
        bm = nvds_create_batch_meta(1);
        fm = nvds_acquire_frame_meta_from_pool(bm);
        nvds_add_frame_meta_to_batch(bm, fm);
        g_fail_hip_copy_d2h_at = 1;
        CHECK(!nvdspreprocess_attach_tensor(gbuf, bm, &vf, &cg, 0, &meta_id),
              "typed FP16 D2H fail (1018-1020)");
        g_fail_hip_alloc_at = 2; /* 1=float tensor alloc, 2=typed alloc */
        CHECK(!nvdspreprocess_attach_tensor(gbuf, bm, &vf, &cg, 0, &meta_id),
              "typed FP16 hip_alloc fail (1033-1036)");
        g_fail_hip_alloc_at = 0;

        /* 2d: copy_preprocess_um device copy failure (645-649). */
        CHECK(nvdspreprocess_attach_tensor(gbuf, bm, &vf, &cg, 0, &meta_id),
              "attach device FP16 tensor");
        if (bm->batch_user_meta_list) {
            NvDsUserMeta *um = (NvDsUserMeta *)bm->batch_user_meta_list->data;
            g_fail_hip_copy_dev = 1;
            CHECK(um->base_meta.copy_func(um, nullptr) == nullptr,
                  "copy_preprocess_um hip_copy_device fail (645-649)");
        }
        nvds_destroy_batch_meta(bm);

        /* 2e: on_device surface view + roi_to_tensor fail -> cannot fall back to host (912-915). */
        NvBufSurfaceCreateParams dp{};
        dp.width = 16;
        dp.height = 16;
        dp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
        dp.layout = NVBUF_LAYOUT_PITCH;
        dp.memType = NVBUF_MEM_CUDA_DEVICE;
        NvBufSurface *ds = nullptr;
        if (__real_NvBufSurfaceCreate(&ds, 1, &dp) == 0 && ds &&
            ds->memType == NVBUF_MEM_CUDA_DEVICE) {
            ds->numFilled = 1;
            gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(gbuf),
                                      g_quark_from_static_string("nvbufsurface"), ds, nullptr);
            bm = nvds_create_batch_meta(1);
            fm = nvds_acquire_frame_meta_from_pool(bm);
            nvds_add_frame_meta_to_batch(bm, fm);
            g_fail_surf_map_at = 1;
            g_fail_hip_roi = 1;
            CHECK(!nvdspreprocess_attach_tensor(gbuf, bm, &vf, &cg, 0, &meta_id),
                  "on_device view fails when HIP roi_to_tensor fails (912-915)");
            g_fail_surf_map_at = 0;
            g_fail_hip_roi = 0;
            gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(gbuf),
                                      g_quark_from_static_string("nvbufsurface"), nullptr, nullptr);
            nvds_destroy_batch_meta(bm);
            NvBufSurfaceDestroy(ds);
        }
        else if (ds) {
            NvBufSurfaceDestroy(ds);
        }

        /* 2f: publish_device_tensor with NULL tensor_name (1168). */
        {
            void *dp_mem = nullptr;
            if (__real_nvdspreprocess_hip_alloc(&dp_mem, 64) == 0 && dp_mem) {
                NvDsBatchMeta *bm2 = nvds_create_batch_meta(1);
                NvDsRoiMeta rm{};
                int shape[4] = {1, 1, 4, 4};
                CHECK(nvdspreprocess_publish_device_tensor(bm2, dp_mem, 64, shape, 4, &cg, nullptr,
                                                           0, &rm, 1, &meta_id),
                      "publish_device_tensor NULL tensor_name (1168)");
                nvds_destroy_batch_meta(bm2);
            }
        }

        gst_video_frame_unmap(&vf);
        gst_buffer_unref(gbuf);
    }
    unlink(cfg_file.c_str());
}

static void test_sequence_faults(void)
{
    /* 1. sequence_open error paths (always runnable even on CPU!). */
    NvDsPreprocessCfg cfg{};
    cfg.sequence_custom = true;
    cfg.custom_lib_path = FAIL_LIB_1;
    cfg.network_input_shape = {1, 3, 2, 8, 8};

    g_hide_hip = 1;
    CHECK(nvdspreprocess_sequence_open(&cfg, "", 0) == nullptr, "open fails without HIP (564-566)");
    g_hide_hip = 0;

    if (!__real_nvdspreprocess_hip_available())
        return;

    /* tensor_bytes == 0 via dim<=0, mul overflow, and *sizeof(float) overflow (387, 391,
     * 570-571). */
    cfg.network_input_shape = {1, 0, 2, 8, 8};
    CHECK(nvdspreprocess_sequence_open(&cfg, "", 0) == nullptr, "open dim==0 fails (387, 570-571)");
    cfg.network_input_shape = {1 << 20, 1 << 20, 1 << 20, 8, 8};
    CHECK(nvdspreprocess_sequence_open(&cfg, "", 0) == nullptr, "open overflow fails (387)");
    cfg.network_input_shape = {1 << 30, 1 << 30, 4, 1, 1};
    CHECK(nvdspreprocess_sequence_open(&cfg, "", 0) == nullptr,
          "open *sizeof(float) overflow fails (391)");

    /* Library missing sequence symbols (597-600). */
    cfg.network_input_shape = {1, 3, 2, 8, 8};
    CHECK(nvdspreprocess_sequence_open(&cfg, "", 0) == nullptr,
          "open fails when lib misses sequence symbols (597-600)");

#ifdef STANDIN_LIB
    /* Non-lockstep edge sessions: empty src_ids (346, 283), wildcard src_ids={-1} (349),
     * HipTensorAcquirer::acquire fail (51-52), release(nullptr) (59), tensor_bytes(empty) (383),
     * and sample_rgb clamping when pipeline dims > frame dims (242, 244). */
    {
        NvDsPreprocessCfg scfg{};
        scfg.sequence_custom = TRUE;
        scfg.custom_lib_path = STANDIN_LIB;
        scfg.network_input_shape = {1, 3, 1, 8, 8};
        scfg.user_configs = {{"standin-release-null", "1"}, {"standin-shape-rank", "0"}};
        NvDsPreprocessGroup eg{};
        eg.process_on_roi = FALSE;
        scfg.groups = {eg}; /* empty src_ids -> hits lockstep_sources 346 & group_has_src 283 */
        void *s_empty = nvdspreprocess_sequence_open(&scfg, "", 0);
        CHECK(s_empty != nullptr, "open empty src_ids session (346)");
        if (s_empty) {
            GstVideoInfo si;
            GstVideoFrame svf;
            GstBuffer *sbuf = make_frame_buf(GST_VIDEO_FORMAT_NV12, 16, 16, &si, &svf);
            NvDsBatchMeta *sbm = nvds_create_batch_meta(1);
            NvDsFrameMeta *sfm = nvds_acquire_frame_meta_from_pool(sbm);
            sfm->source_id = 0;
            sfm->pipeline_width = 64;  /* > frame width 16 -> hits sample_rgb clamp (242) */
            sfm->pipeline_height = 64; /* > frame height 16 -> hits sample_rgb clamp (244) */
            nvds_add_frame_meta_to_batch(sbm, sfm);
            guint smid = 1;
            /* 1st push: fail acquirer->acquire() (2nd hip_alloc) -> hits 51-52 & 59! */
            g_fail_hip_alloc_at = 2;
            CHECK(nvdspreprocess_sequence_push(s_empty, sbuf, sbm, &svf, &scfg, 0, &smid),
                  "acquirer acquire fail & release(null) (51-52, 59)");
            g_fail_hip_alloc_at = 0;
            /* 2nd push: standin-shape-rank=0 returns empty shape -> hits tensor_bytes(empty) 383!
             */
            CHECK(nvdspreprocess_sequence_push(s_empty, sbuf, sbm, &svf, &scfg, 0, &smid),
                  "empty returned shape hits tensor_bytes(empty) (383)");
            nvds_destroy_batch_meta(sbm);
            gst_video_frame_unmap(&svf);
            gst_buffer_unref(sbuf);
            nvdspreprocess_sequence_close(s_empty);
        }

        scfg.groups[0].src_ids = {-1};
        void *s_wild = nvdspreprocess_sequence_open(&scfg, "", 0);
        CHECK(s_wild != nullptr, "open wildcard src_ids={-1} session (349)");
        nvdspreprocess_sequence_close(s_wild);
    }

    /* Open real standin sequence lib with 2-source lockstep to cover push/loader/lockstep
     * edge paths! */
    cfg.custom_lib_path = STANDIN_LIB;
    NvDsPreprocessGroup g{};
    g.src_ids = {0, 1};
    g.process_on_roi = TRUE;
    g.rois.push_back({0, {{0.f, 0.f, 8.f, 8.f}}});
    g.rois.push_back({1, {{0.f, 0.f, 8.f, 8.f}}});
    cfg.groups = {g};
    void *sess = nvdspreprocess_sequence_open(&cfg, "", 0);
    CHECK(sess != nullptr, "open standin sequence lib");
    if (!sess)
        return;

    guint meta_id = 1;
    GstVideoInfo info;
    GstVideoFrame vf;
    GstBuffer *nvbuf = make_frame_buf(GST_VIDEO_FORMAT_NV12, 16, 16, &info, &vf);

    /* hip_select_device fail (653). */
    NvDsBatchMeta *bm = nvds_create_batch_meta(2);
    g_fail_hip_select_at = 1;
    CHECK(!nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
          "push hip_select_device fail (653)");

    /* Empty frame_meta_list -> uses vf fallback (679-683) + load_gst_frame NV12 (186-189) +
     * lockstep skips source -1 (724-726). */
    CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
          "push with empty frame_meta_list uses vf NV12 (186-189, 679-683, 724-726)");

    /* Frame with fw=0, fh=0 falling back to vf (671, 673), NULL frame node skipped (665),
     * plus frame_num mismatch across lockstep sources (529-530), plus hip_alloc fail (715-717,
     * 770-772). */
    NvDsFrameMeta *fm0 = nvds_acquire_frame_meta_from_pool(bm);
    fm0->source_id = 0;
    fm0->frame_num = 1;
    fm0->pipeline_width = 0;
    fm0->pipeline_height = 0;
    nvds_add_frame_meta_to_batch(bm, fm0);
    bm->frame_meta_list = g_list_prepend(bm->frame_meta_list, nullptr);
    CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
          "push lockstep src 0 frame 1 (665, 671, 673, 733, 736)");
    bm->frame_meta_list = g_list_remove_all(bm->frame_meta_list, nullptr);

    NvDsBatchMeta *bm2 = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm1 = nvds_acquire_frame_meta_from_pool(bm2);
    fm1->source_id = 1;
    fm1->frame_num = 2; /* != 1 -> lockstep mismatch (529-530) */
    nvds_add_frame_meta_to_batch(bm2, fm1);
    CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm2, &vf, &cfg, 0, &meta_id),
          "push lockstep src 1 frame 2 mismatch (529-530)");

    /* hip_alloc fail during push (715-717, 770-772). */
    g_fail_hip_alloc_at = 1;
    CHECK(!nvdspreprocess_sequence_push(sess, nvbuf, bm2, &vf, &cfg, 0, &meta_id),
          "push hip_alloc fail (715-717, 770-772)");

    /* Unmatched source_id -> picked empty returns TRUE (687, 288, 314). */
    fm1->source_id = 9;
    CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm2, &vf, &cfg, 0, &meta_id),
          "push unmatched source returns TRUE (288, 314, 687)");

    /* Out-of-frame ROI -> rois_ok == false returns FALSE (322, 685). */
    NvDsPreprocessCfg bad_roi_cfg = cfg;
    bad_roi_cfg.groups[0].rois[0].second = {{1000.f, 1000.f, 8.f, 8.f}};
    CHECK(!nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &bad_roi_cfg, 0, &meta_id),
          "push out-of-frame ROI returns FALSE (322, 685)");

    /* Host NV12 NvBufSurface loader (197-232) & map fail (203). */
    NvBufSurfaceCreateParams hcp{};
    hcp.width = 16;
    hcp.height = 16;
    hcp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    hcp.layout = NVBUF_LAYOUT_PITCH;
    hcp.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *hs = nullptr;
    if (__real_NvBufSurfaceCreate(&hs, 1, &hcp) == 0 && hs) {
        hs->numFilled = 1;
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(nvbuf),
                                  g_quark_from_static_string("nvbufsurface"), hs, nullptr);
        fm0->pipeline_width = 16;
        fm0->pipeline_height = 16;
        CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
              "load_host_surface NV12");
        g_fail_surf_map_at = 1;
        CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
              "load_host_surface map fail falls back to vf (203)");
        /* Host surface index >= numFilled (200) and height=1 / zero pitches (213, 222, 224). */
        fm0->batch_id = 1;
        CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
              "load_host_surface index>=numFilled falls back (200)");
        fm0->batch_id = 0;
        uint32_t h_saved_h = hs->surfaceList[0].height;
        uint32_t h_saved_p0 = hs->surfaceList[0].planeParams.pitch[0];
        uint32_t h_saved_p1 = hs->surfaceList[0].planeParams.pitch[1];
        hs->surfaceList[0].height = 1;
        hs->surfaceList[0].planeParams.pitch[0] = 0;
        hs->surfaceList[0].planeParams.pitch[1] = 0;
        CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
              "load_host_surface height=1 zero pitches (213, 222, 224)");
        hs->surfaceList[0].height = h_saved_h;
        hs->surfaceList[0].planeParams.pitch[0] = h_saved_p0;
        hs->surfaceList[0].planeParams.pitch[1] = h_saved_p1;

        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(nvbuf),
                                  g_quark_from_static_string("nvbufsurface"), nullptr, nullptr);
        NvBufSurfaceDestroy(hs);
    }

    /* Device NV12 NvBufSurface loader (136-174) & D2H error (160, 170) & bad format (147) & NULL
     * dataPtr (143). */
    hcp.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *ds = nullptr;
    if (__real_NvBufSurfaceCreate(&ds, 1, &hcp) == 0 && ds &&
        ds->memType == NVBUF_MEM_CUDA_DEVICE) {
        ds->numFilled = 1;
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(nvbuf),
                                  g_quark_from_static_string("nvbufsurface"), ds, nullptr);
        g_fail_hip_copy_d2h_at = 1;
        CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
              "load_device_surface plane 0 D2H fail falls back (160)");
        g_fail_hip_copy_d2h_at = 2;
        CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
              "load_device_surface plane 1 D2H fail falls back (170)");
        g_fail_hip_copy_d2h_at = 0;

        /* Unsupported colorFormat (147) and NULL dataPtr (143) -> fall back to vf. */
        NvBufSurfaceColorFormat saved_fmt = ds->surfaceList[0].colorFormat;
        void *saved_ptr = ds->surfaceList[0].dataPtr;
        ds->surfaceList[0].colorFormat = NVBUF_COLOR_FORMAT_BGR;
        CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
              "load_device_surface unsupported format (147)");
        ds->surfaceList[0].colorFormat = saved_fmt;
        ds->surfaceList[0].dataPtr = nullptr;
        CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
              "load_device_surface NULL dataPtr (143)");
        ds->surfaceList[0].dataPtr = saved_ptr;

        /* No vf fallback + unsupported format -> load_gst_frame(NULL) (179) & fail (709-710). */
        ds->surfaceList[0].colorFormat = NVBUF_COLOR_FORMAT_BGR;
        CHECK(!nvdspreprocess_sequence_push(sess, nvbuf, bm, nullptr, &cfg, 0, &meta_id),
              "no loader succeeds -> push returns FALSE (179, 709-710)");
        ds->surfaceList[0].colorFormat = saved_fmt;

        /* Device surface index>=numFilled (140), height=0 copy_device_plane fail (130), and
         * height=1 / num_planes=0 / pitch=0 fallback (153, 157, 165, 168). */
        fm0->batch_id = 1;
        CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
              "load_device_surface index>=numFilled (140)");
        fm0->batch_id = 0;
        uint32_t d_saved_h = ds->surfaceList[0].height;
        uint32_t d_saved_np = ds->surfaceList[0].planeParams.num_planes;
        uint32_t d_saved_pitch = ds->surfaceList[0].pitch;
        ds->surfaceList[0].height = 0;
        CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
              "load_device_surface height=0 fails copy_device_plane (130)");
        ds->surfaceList[0].height = 1;
        ds->surfaceList[0].planeParams.num_planes = 0;
        ds->surfaceList[0].pitch = 0;
        CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm, &vf, &cfg, 0, &meta_id),
              "load_device_surface height=1 num_planes=0 pitch=0 (153, 157, 165, 168)");
        ds->surfaceList[0].height = d_saved_h;
        ds->surfaceList[0].planeParams.num_planes = d_saved_np;
        ds->surfaceList[0].pitch = d_saved_pitch;

        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(nvbuf),
                                  g_quark_from_static_string("nvbufsurface"), nullptr, nullptr);
        NvBufSurfaceDestroy(ds);
    }
    else if (ds) {
        NvBufSurfaceDestroy(ds);
    }

    /* Negative int cast from huge pipeline_width/height hits held.frame_w/h <= 0 (738, 740),
     * and lockstep drain with acquire_frame_meta NULL hits submit_held 471 & drain_lockstep 547! */
    {
        NvDsBatchMeta *bm3 = nvds_create_batch_meta(2);
        NvDsFrameMeta *f0 = nvds_acquire_frame_meta_from_pool(bm3);
        f0->source_id = 0;
        f0->frame_num = 100;
        f0->pipeline_width = (guint)-1;
        f0->pipeline_height = (guint)-1;
        nvds_add_frame_meta_to_batch(bm3, f0);
        CHECK(nvdspreprocess_sequence_push(sess, nvbuf, bm3, &vf, &cfg, 0, &meta_id),
              "lockstep push with negative-int pipeline dims (738, 740)");
        nvds_destroy_batch_meta(bm3);

        /* Drain existing queued frames cleanly by using a fresh lockstep session for 471/547. */
        void *sess2 = nvdspreprocess_sequence_open(&cfg, "", 0);
        if (sess2) {
            NvDsBatchMeta *b0 = nvds_create_batch_meta(1);
            NvDsFrameMeta *mf0 = nvds_acquire_frame_meta_from_pool(b0);
            mf0->source_id = 0;
            mf0->frame_num = 7;
            nvds_add_frame_meta_to_batch(b0, mf0);
            CHECK(nvdspreprocess_sequence_push(sess2, nvbuf, b0, &vf, &cfg, 0, &meta_id),
                  "sess2 push src 0 frame 7");

            NvDsBatchMeta *b1 = nvds_create_batch_meta(1);
            NvDsFrameMeta *mf1 = nvds_acquire_frame_meta_from_pool(b1);
            mf1->source_id = 1;
            mf1->frame_num = 7;
            nvds_add_frame_meta_to_batch(b1, mf1);
            g_fail_acq_frame_meta = 1;
            CHECK(!nvdspreprocess_sequence_push(sess2, nvbuf, b1, &vf, &cfg, 0, &meta_id),
                  "sess2 drain fails when acquire_frame_meta returns NULL (471, 547)");
            g_fail_acq_frame_meta = 0;
            nvds_destroy_batch_meta(b0);
            nvds_destroy_batch_meta(b1);
            nvdspreprocess_sequence_close(sess2);
        }
    }

    /* Unsupported GstVideoFrame format BGRx (193). */
    GstVideoInfo binfo;
    GstVideoFrame bvf;
    GstBuffer *bbuf = make_frame_buf(GST_VIDEO_FORMAT_BGRx, 16, 16, &binfo, &bvf);
    CHECK(!nvdspreprocess_sequence_push(sess, bbuf, bm, &bvf, &cfg, 0, &meta_id),
          "load_gst_frame unsupported BGRx returns FALSE (193)");
    gst_video_frame_unmap(&bvf);
    gst_buffer_unref(bbuf);

    nvds_destroy_batch_meta(bm);
    nvds_destroy_batch_meta(bm2);
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(nvbuf);
    nvdspreprocess_sequence_close(sess);
#endif
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_roi_header_edges();
    test_tensor_host_and_hip_faults();
    test_sequence_faults();

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvdspreprocess faults ok\n");
    return 0;
}
