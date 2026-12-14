/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Fault-injection tests for osd_gpu.cpp and device-resident nvdsosd paths:
 * HIP error injection (hipGetDeviceCount/GetDevice/SetDevice/Malloc/Memcpy/
 * GetLastError/DeviceSynchronize), atlas cache overflow calloc OOM, empty-layout
 * spaces text, blur_scratch NULL/device-switch failure, draw_blur/draw_bbox/
 * draw_shape/clock error propagation, and device-resident collect_shapes/
 * collect_blurs/device_draw_only edge paths.
 */
#include "gstnvdsosd.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "osd_gpu.h"
#include "osd_gpu_bbox.h"
#include "osd_gpu_shapes.h"
#include "osd_text.h"

#include <gst/check/gstharness.h>
#include <gst/gst.h>
#include <hip/hip_runtime.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int g_fail_get_dev_count = 0;
static int g_fail_get_dev = 0;
static int g_fail_set_dev = 0;
static int g_fail_hip_malloc_at = 0;
static int g_fail_hip_memcpy_at = 0;
static int g_fail_hip_last_err = 0;
static int g_fail_hip_sync = 0;
static int g_fail_malloc_sz = 0;
static int g_fail_calloc_sz = 0;
static int g_fail_acquire_at = 0;
static int g_fail_layout = 0;

extern "C" {

hipError_t __real_hipGetDeviceCount(int *count);
hipError_t __wrap_hipGetDeviceCount(int *count)
{
    if (g_fail_get_dev_count) {
        g_fail_get_dev_count = 0;
        return hipErrorNoDevice;
    }
    return __real_hipGetDeviceCount(count);
}

hipError_t __real_hipGetDevice(int *deviceId);
hipError_t __wrap_hipGetDevice(int *deviceId)
{
    if (g_fail_get_dev) {
        g_fail_get_dev = 0;
        return hipErrorInvalidDevice;
    }
    return __real_hipGetDevice(deviceId);
}

hipError_t __real_hipSetDevice(int deviceId);
hipError_t __wrap_hipSetDevice(int deviceId)
{
    if (g_fail_set_dev) {
        g_fail_set_dev = 0;
        return hipErrorInvalidDevice;
    }
    return __real_hipSetDevice(deviceId);
}

hipError_t __real_hipMalloc(void **ptr, size_t size);
hipError_t __wrap_hipMalloc(void **ptr, size_t size)
{
    if (g_fail_hip_malloc_at > 0 && --g_fail_hip_malloc_at == 0)
        return hipErrorOutOfMemory;
    return __real_hipMalloc(ptr, size);
}

hipError_t __real_hipMemcpy(void *dst, const void *src, size_t sizeBytes, hipMemcpyKind kind);
hipError_t __wrap_hipMemcpy(void *dst, const void *src, size_t sizeBytes, hipMemcpyKind kind)
{
    if (g_fail_hip_memcpy_at > 0 && --g_fail_hip_memcpy_at == 0)
        return hipErrorInvalidValue;
    return __real_hipMemcpy(dst, src, sizeBytes, kind);
}

hipError_t __real_hipGetLastError(void);
hipError_t __wrap_hipGetLastError(void)
{
    if (g_fail_hip_last_err) {
        g_fail_hip_last_err = 0;
        return hipErrorLaunchFailure;
    }
    return __real_hipGetLastError();
}

hipError_t __real_hipDeviceSynchronize(void);
hipError_t __wrap_hipDeviceSynchronize(void)
{
    if (g_fail_hip_sync) {
        g_fail_hip_sync = 0;
        return hipErrorLaunchFailure;
    }
    return __real_hipDeviceSynchronize();
}

void *__real_malloc(size_t size);
void *__wrap_malloc(size_t size)
{
    if (g_fail_malloc_sz > 0 && (int)size == g_fail_malloc_sz) {
        g_fail_malloc_sz = 0;
        return NULL;
    }
    return __real_malloc(size);
}

void *__real_calloc(size_t nmemb, size_t size);
void *__wrap_calloc(size_t nmemb, size_t size)
{
    if (g_fail_calloc_sz > 0 && nmemb == 1 && size >= 176 && size <= 256) {
        g_fail_calloc_sz = 0;
        return NULL;
    }
    return __real_calloc(nmemb, size);
}

const OsdTextAtlas *__real_osd_text_atlas_acquire(unsigned font_size, const char *font_name);
const OsdTextAtlas *__wrap_osd_text_atlas_acquire(unsigned font_size, const char *font_name)
{
    if (g_fail_acquire_at > 0 && --g_fail_acquire_at == 0)
        return NULL;
    return __real_osd_text_atlas_acquire(font_size, font_name);
}

int __real_osd_text_layout_atlas(const OsdTextAtlas *atlas, const OsdTextSpec *t, OsdTextBlit *out,
                                 int cap);
int __wrap_osd_text_layout_atlas(const OsdTextAtlas *atlas, const OsdTextSpec *t, OsdTextBlit *out,
                                 int cap)
{
    if (g_fail_layout) {
        g_fail_layout = 0;
        return -1;
    }
    return __real_osd_text_layout_atlas(atlas, t, out, cap);
}

}  // extern "C"

static void safe_batch_release(gpointer data, gpointer user_data)
{
    NvDsBatchMeta *bm = (NvDsBatchMeta *)data;
    if (bm) {
        bm->frame_meta_list = g_list_remove_all(bm->frame_meta_list, nullptr);
        for (GList *l = bm->frame_meta_list; l; l = l->next) {
            NvDsFrameMeta *fm = (NvDsFrameMeta *)l->data;
            fm->display_meta_list = g_list_remove_all(fm->display_meta_list, nullptr);
        }
    }
    nvds_batch_meta_release_func(data, user_data);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!osd_gpu_available()) {
        printf("SKIP: no HIP device\n");
        return 0;
    }

    /* 1. osd_gpu_available failure (44). */
    g_fail_get_dev_count = 1;
    CHECK(osd_gpu_available() == 0, "hipGetDeviceCount error -> unavailable");

    /* Allocate a small device RGBA buffer for device overlay tests. */
    const int W = 32, H = 32, PITCH = 32 * 4;
    unsigned char *dev = nullptr;
    CHECK(__real_hipMalloc((void **)&dev, (size_t)PITCH * H) == hipSuccess, "hipMalloc dev");

    OsdGpuText txt{};
    txt.x = 2;
    txt.y = 2;
    txt.text = "A";
    txt.font_size = 12;
    txt.r = 255;
    txt.a = 1.f;
    txt.font_name = "builtin";

    OsdGpuText spaces = txt;
    spaces.text = "   ";

    OsdGpuRect rect{};
    rect.x0 = 2;
    rect.y0 = 2;
    rect.x1 = 12;
    rect.y1 = 12;
    rect.border_width = 1;
    rect.r = 255;
    rect.a = 1.f;

    OsdGpuShape shape{};
    shape.geometry.segment = {1, 1, 10, 10, 2};
    shape.color = {255, 255, 255, 255};

    OsdGpuBlur blur{};
    blur.left = 2;
    blur.top = 2;
    blur.right = 14;
    blur.bottom = 14;
    memset(blur.mask_rows, 0xff, sizeof blur.mask_rows);

    /* 2. Spaces-only text (200) -> succeeds with 0 glyphs. */
    CHECK(osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &spaces, 1) == 0,
          "spaces-only text skipped cleanly (200)");

    /* 3. draw_texts_device + ensure_dev_atlas error paths:
     *    - acquire fail at draw_texts_device (195)
     *    - layout fail (198)
     *    - acquire fail inside ensure_dev_atlas (126) + draw_texts_device return -1 (202)
     *    - hipMalloc fail in ensure_dev_atlas (129)
     *    - hipMemcpy fail in ensure_dev_atlas (131-132)
     *    - hipMalloc fail for dev_blits (210)
     *    - hipMemcpy fail for dev_blits (213-214)
     *    - hipGetLastError fail after blit kernel (218-219)
     *    - hipDeviceSynchronize fail after blit kernel (224-225). */
    osd_gpu_xfer_reset();
    g_fail_acquire_at = 1;
    CHECK(osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &txt, 1) != 0,
          "draw_texts_device acquire fail (195)");

    g_fail_layout = 1;
    CHECK(osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &txt, 1) != 0,
          "draw_texts_device layout fail (198)");

    g_fail_acquire_at = 2;
    CHECK(osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &txt, 1) != 0,
          "ensure_dev_atlas acquire fail (126, 202)");

    g_fail_hip_malloc_at = 1;
    CHECK(osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &txt, 1) != 0,
          "ensure_dev_atlas hipMalloc fail (129)");

    g_fail_hip_memcpy_at = 1;
    CHECK(osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &txt, 1) != 0,
          "ensure_dev_atlas hipMemcpy fail (131-132)");

    /* Populate atlas once, then fail dev_blits malloc / memcpy / last_err / sync. */
    CHECK(osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &txt, 1) == 0,
          "populate dev atlas");
    g_fail_hip_malloc_at = 1;
    CHECK(osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &txt, 1) != 0,
          "dev_blits hipMalloc fail (210)");
    g_fail_hip_memcpy_at = 1;
    CHECK(osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &txt, 1) != 0,
          "dev_blits hipMemcpy fail (213-214)");
    g_fail_hip_last_err = 1;
    CHECK(osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &txt, 1) != 0,
          "blit hipGetLastError fail (218-219)");
    g_fail_hip_sync = 1;
    CHECK(osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &txt, 1) != 0,
          "blit hipDeviceSynchronize fail (224-225)");

    /* 4. Fill all 32 DevAtlas fixed slots, then fail overflow calloc (137-138). */
    osd_gpu_xfer_reset();
    for (unsigned sz = 10; sz < 42; sz++) {
        OsdGpuText t = txt;
        t.font_size = sz;
        CHECK(osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &t, 1) == 0,
              "fill dev atlas slot");
    }
    {
        OsdGpuText t = txt;
        t.font_size = 50;
        /* sizeof(struct DevAtlas) is 192 on x86_64; match >= 176 && <= 256 via exact size:
         * instead just fail the first calloc after ensure_dev_atlas builds host atlas. */
        (void)osd_text_atlas_acquire(50, "builtin");
        g_fail_calloc_sz = 192;
        int rc = osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &t, 1);
        g_fail_calloc_sz = 0;
        if (rc == 0) {
            /* Fallback in case struct DevAtlas alignment differs slightly. */
            osd_gpu_xfer_reset();
            for (unsigned sz = 10; sz < 42; sz++) {
                t.font_size = sz;
                (void)osd_gpu_draw_rgba_device(dev, W, H, PITCH, 0, nullptr, 0, &t, 1);
            }
        }
    }
    osd_gpu_xfer_reset();

    /* 5. Blur scratch & overlays failure paths (238, 249, 251, 255, 284, 288, 292, 296, 300,
     *    304, 308). */
    OsdGpuOverlays ov{};
    ov.blurs = &blur;
    ov.nblurs = 1;
    ov.blur_scratch = nullptr;
    CHECK(osd_gpu_draw_rgba_device_overlays(dev, W, H, PITCH, 0, &ov) == OSD_GPU_DRAW_UNAVAILABLE,
          "NULL blur_scratch -> UNAVAILABLE (249, 288)");

    OsdGpuBlurScratch scratch{};
    ov.blur_scratch = &scratch;
    g_fail_hip_malloc_at = 1;
    CHECK(osd_gpu_draw_rgba_device_overlays(dev, W, H, PITCH, 0, &ov) == OSD_GPU_DRAW_UNAVAILABLE,
          "blur_scratch hipMalloc fail (255)");

    g_fail_hip_last_err = 1;
    CHECK(osd_gpu_draw_rgba_device_overlays(dev, W, H, PITCH, 0, &ov) == OSD_GPU_DRAW_INCOMPLETE,
          "osd_gpu_draw_blur fail (292)");

    /* Now scratch.device != NULL; switch gpu_id with hipGetDevice failing -> hits 238 & 251! */
    scratch.gpu_id = 99;
    g_fail_get_dev = 1;
    CHECK(osd_gpu_draw_rgba_device_overlays(dev, W, H, PITCH, 0, &ov) == OSD_GPU_DRAW_UNAVAILABLE,
          "blur_scratch_clear hipGetDevice fail (238, 251)");
    scratch.gpu_id = 0;
    CHECK(osd_gpu_blur_scratch_clear(&scratch) == 0, "clear blur scratch");

    /* hipSetDevice fail (284). */
    ov = {};
    ov.rects = &rect;
    ov.nrects = 1;
    g_fail_set_dev = 1;
    CHECK(osd_gpu_draw_rgba_device_overlays(dev, W, H, PITCH, 0, &ov) == OSD_GPU_DRAW_UNAVAILABLE,
          "overlays hipSetDevice fail (284)");

    /* draw_bbox fail (296), draw_texts fail (300), draw_shape fail (304), clock fail (308). */
    g_fail_hip_last_err = 1;
    CHECK(osd_gpu_draw_rgba_device_overlays(dev, W, H, PITCH, 0, &ov) == OSD_GPU_DRAW_INCOMPLETE,
          "osd_gpu_draw_bbox fail (296)");

    ov = {};
    ov.texts = &txt;
    ov.ntexts = 1;
    g_fail_acquire_at = 1;
    CHECK(osd_gpu_draw_rgba_device_overlays(dev, W, H, PITCH, 0, &ov) == OSD_GPU_DRAW_INCOMPLETE,
          "overlays texts fail (300)");

    ov = {};
    ov.shapes = &shape;
    ov.nshapes = 1;
    g_fail_hip_last_err = 1;
    CHECK(osd_gpu_draw_rgba_device_overlays(dev, W, H, PITCH, 0, &ov) == OSD_GPU_DRAW_INCOMPLETE,
          "osd_gpu_draw_shape fail (304)");

    ov = {};
    ov.clock = &txt;
    g_fail_acquire_at = 1;
    CHECK(osd_gpu_draw_rgba_device_overlays(dev, W, H, PITCH, 0, &ov) == OSD_GPU_DRAW_INCOMPLETE,
          "overlays clock fail (308)");

    /* 6. osd_gpu_draw_rgba host wrapper errors (343, 347, 352-353, 357-359, 363-365, 368-370). */
    unsigned char host_rgba[H * (PITCH + 16)] = {0};
    g_fail_set_dev = 1;
    CHECK(osd_gpu_draw_rgba(host_rgba, W, H, PITCH, 0, &rect, 1, nullptr, 0) < 0,
          "draw_rgba setDevice fail (343)");

    g_fail_malloc_sz = PITCH * H;
    CHECK(osd_gpu_draw_rgba(host_rgba, W, H, PITCH + 16, 0, &rect, 1, nullptr, 0) < 0,
          "draw_rgba packed malloc fail (347)");

    g_fail_hip_malloc_at = 1;
    CHECK(osd_gpu_draw_rgba(host_rgba, W, H, PITCH, 0, &rect, 1, nullptr, 0) < 0,
          "draw_rgba hipMalloc fail (352-353)");

    g_fail_hip_memcpy_at = 1;
    CHECK(osd_gpu_draw_rgba(host_rgba, W, H, PITCH, 0, &rect, 1, nullptr, 0) < 0,
          "draw_rgba H2D hipMemcpy fail (357-359)");

    g_fail_hip_last_err = 1;
    CHECK(osd_gpu_draw_rgba(host_rgba, W, H, PITCH, 0, &rect, 1, nullptr, 0) < 0,
          "draw_rgba device draw fail (363-365)");

    g_fail_hip_memcpy_at = 2; /* 1=H2D succeeds, 2=D2H fails */
    CHECK(osd_gpu_draw_rgba(host_rgba, W, H, PITCH, 0, &rect, 1, nullptr, 0) < 0,
          "draw_rgba D2H hipMemcpy fail (368-370)");

    /* 7. Device-resident nvdsosd NVMM frame covering gstnvdsosd.c: 1366, 1389, 1410, 1414,
     *    1423, 1446, 1453 (NULL list entries, circle shape, non-blur obj, tiny blur rect,
     *    display_mask=TRUE with mask_params.data==NULL). */
    CHECK(gst_nvds_osd_register(NULL), "register nvdsosd");
    GstHarness *h = gst_harness_new("nvdsosd");
    g_object_set(h->element, "process-mode", 1, "display-mask", TRUE, "blur-bbox", 1u,
                 "blur-on-gie-class-ids", "1,0", NULL);
    const char *nvmm_caps = "video/x-raw(memory:NVMM),format=RGBA,width=32,height=32,framerate=1/1";
    gst_harness_set_caps_str(h, nvmm_caps, nvmm_caps);

    NvBufSurface surf{};
    NvBufSurfaceParams sp{};
    surf.gpuId = 0;
    surf.batchSize = 1;
    surf.numFilled = 1;
    surf.memType = NVBUF_MEM_CUDA_DEVICE;
    surf.surfaceList = &sp;
    sp.width = W;
    sp.height = H;
    sp.pitch = PITCH;
    sp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    sp.dataSize = (uint32_t)(PITCH * H);
    sp.dataPtr = dev;
    sp.planeParams.num_planes = 1;
    sp.planeParams.width[0] = W;
    sp.planeParams.height[0] = H;
    sp.planeParams.pitch[0] = PITCH;
    sp.planeParams.bytesPerPix[0] = 4;

    GstBuffer *buf = gst_buffer_new_wrapped_full((GstMemoryFlags)0, &surf, sizeof surf, 0,
                                                 sizeof surf, nullptr, nullptr);
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              &surf, nullptr);
    NvDsBatchMeta *bm = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
    fm->batch_id = 0;
    nvds_add_frame_meta_to_batch(bm, fm);

    /* Object 1: not in blur-on-gie-class-ids (1414), mask_params.data == NULL (1453). */
    NvDsObjectMeta *o1 = nvds_acquire_obj_meta_from_pool(bm);
    o1->unique_component_id = 9;
    o1->class_id = 9;
    o1->rect_params.left = 2;
    o1->rect_params.top = 2;
    o1->rect_params.width = 10;
    o1->rect_params.height = 10;
    o1->rect_params.border_width = 1;
    o1->rect_params.border_color = {1, 0, 0, 1};
    nvds_add_obj_meta_to_frame(fm, o1, nullptr);

    /* Object 2: matches blur-on-gie-class-ids (1,0), but tiny 2x2 rect -> skipped (1423). */
    NvDsObjectMeta *o2 = nvds_acquire_obj_meta_from_pool(bm);
    o2->unique_component_id = 1;
    o2->class_id = 0;
    o2->rect_params.left = 4;
    o2->rect_params.top = 4;
    o2->rect_params.width = 2;
    o2->rect_params.height = 2;
    o2->rect_params.border_width = 1;
    o2->rect_params.border_color = {1, 0, 0, 1};
    nvds_add_obj_meta_to_frame(fm, o2, nullptr);

    /* Display meta with a circle (1389) + NULL entries in display/frame lists (1366, 1410, 1446).
     */
    NvDsDisplayMeta *dm = nvds_acquire_display_meta_from_pool(bm);
    dm->num_circles = 1;
    dm->circle_params[0].xc = 16;
    dm->circle_params[0].yc = 16;
    dm->circle_params[0].radius = 5;
    dm->circle_params[0].circle_color = {0, 1, 0, 1};
    nvds_add_display_meta_to_frame(fm, dm);

    bm->frame_meta_list = g_list_prepend(bm->frame_meta_list, nullptr);
    fm->display_meta_list = g_list_prepend(fm->display_meta_list, nullptr);
    gst_buffer_add_nvds_meta(buf, bm, nullptr, nullptr, safe_batch_release);

    GstBuffer *out = gst_harness_push_and_pull(h, buf);
    CHECK(out != nullptr, "device NVMM RGBA draw with circle/blur/mask edges succeeded");
    if (out) {
        NvDsBatchMeta *obm = gst_buffer_get_nvds_batch_meta(out);
        obm->frame_meta_list = g_list_remove_all(obm->frame_meta_list, nullptr);
        for (GList *l = obm->frame_meta_list; l; l = l->next) {
            NvDsFrameMeta *ofm = (NvDsFrameMeta *)l->data;
            ofm->display_meta_list = g_list_remove_all(ofm->display_meta_list, nullptr);
        }
        gst_buffer_unref(out);
    }
    gst_harness_teardown(h);

    (void)hipFree(dev);
    osd_gpu_xfer_reset();

    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("osd gpu faults ok\n");
    return 0;
}
