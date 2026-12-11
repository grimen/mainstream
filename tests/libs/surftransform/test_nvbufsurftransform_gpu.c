/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU path for NvBufSurfTransform. SKIP when no HIP device (cpu-ci).
 * Contract: compute_mode=GPU runs HIP; result matches host solid-fill/scale.
 * CompositeBlend: two RGBA CUDA_DEVICE + GRAY8 alpha → blended dest.
 */
#include <stdlib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "nvbufsurface.h"
#include "nvbufsurftransform.h"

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

static int hip_device_count(void)
{
#ifdef __HIP_PLATFORM_AMD__
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess)
        return 0;
    return n;
#else
    return 0;
#endif
}

static NvBufSurface *make(uint32_t w, uint32_t h, NvBufSurfaceColorFormat fmt,
                          NvBufSurfaceMemType mt)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = mt;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    s->numFilled = 1; /* created surfaces start empty (nvbufsurface.h) */
    return s;
}

static double now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000.0 + ts.tv_nsec / 1e6;
}

static uint8_t blend_u8(uint8_t src0, uint8_t src1, uint8_t alpha)
{
    return (uint8_t)(((unsigned)src0 * alpha + (unsigned)src1 * (255u - alpha)) / 255u);
}

static int fill_rgba_mapped(NvBufSurface *s, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    uint8_t *p;
    uint32_t pitch, x, y;
    if (NvBufSurfaceMap(s, -1, -1, NVBUF_MAP_READ_WRITE) != 0)
        return -1;
    p = (uint8_t *)s->surfaceList[0].mappedAddr.addr[0];
    pitch = s->surfaceList[0].planeParams.pitch[0];
    if (!p) {
        NvBufSurfaceUnMap(s, -1, -1);
        return -1;
    }
    for (y = 0; y < s->surfaceList[0].height; y++) {
        for (x = 0; x < s->surfaceList[0].width; x++) {
            uint8_t *px = p + y * pitch + x * 4;
            px[0] = r;
            px[1] = g;
            px[2] = b;
            px[3] = a;
        }
    }
    NvBufSurfaceUnMap(s, -1, -1);
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        return NvBufSurfaceSyncForDevice(s, 0, -1);
    return 0;
}

static int fill_gray8_mapped(NvBufSurface *s, uint8_t v)
{
    uint8_t *p;
    uint32_t pitch, y;
    if (NvBufSurfaceMap(s, -1, -1, NVBUF_MAP_READ_WRITE) != 0)
        return -1;
    p = (uint8_t *)s->surfaceList[0].mappedAddr.addr[0];
    pitch = s->surfaceList[0].planeParams.pitch[0];
    if (!p) {
        NvBufSurfaceUnMap(s, -1, -1);
        return -1;
    }
    for (y = 0; y < s->surfaceList[0].height; y++)
        memset(p + y * pitch, v, s->surfaceList[0].width);
    NvBufSurfaceUnMap(s, -1, -1);
    if (s->memType == NVBUF_MEM_CUDA_DEVICE)
        return NvBufSurfaceSyncForDevice(s, 0, -1);
    return 0;
}

static void destroy4(NvBufSurface *a, NvBufSurface *b, NvBufSurface *c, NvBufSurface *d)
{
    if (a)
        NvBufSurfaceDestroy(a);
    if (b)
        NvBufSurfaceDestroy(b);
    if (c)
        NvBufSurfaceDestroy(c);
    if (d)
        NvBufSurfaceDestroy(d);
}

static void test_composite_blend_cuda_device(void)
{
    NvBufSurface *src0 = make(32, 16, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_DEVICE);
    NvBufSurface *src1 = make(32, 16, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_DEVICE);
    NvBufSurface *alpha = make(32, 16, NVBUF_COLOR_FORMAT_GRAY8, NVBUF_MEM_CUDA_DEVICE);
    NvBufSurface *dst = make(32, 16, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_DEVICE);
    NvBufSurfTransformCompositeBlendParams bp;
    uint8_t *p;
    uint32_t pitch;
    const uint8_t a = 128;

    if (!src0 || !src1 || !alpha || !dst || src0->memType != NVBUF_MEM_CUDA_DEVICE ||
        src1->memType != NVBUF_MEM_CUDA_DEVICE || dst->memType != NVBUF_MEM_CUDA_DEVICE) {
        printf("SKIP CUDA_DEVICE alloc (no VA/HIP surface)\n");
        destroy4(src0, src1, alpha, dst);
        return;
    }
    CHECK(fill_rgba_mapped(src0, 255, 0, 0, 255) == 0, "fill src0 red");
    CHECK(fill_rgba_mapped(src1, 0, 0, 255, 255) == 0, "fill src1 blue");
    CHECK(fill_gray8_mapped(alpha, a) == 0, "fill alpha 128");
    memset(&bp, 0, sizeof(bp));
    bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
    bp.input_buf_count = 2;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "device blend");
    CHECK(NvBufSurfaceSyncForCpu(dst, 0, -1) == 0, "sync dst");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map dst blend");
    p = (uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
    pitch = dst->surfaceList[0].planeParams.pitch[0];
    CHECK(p && p[0] == blend_u8(255, 0, a) && p[1] == 0 && p[2] == blend_u8(0, 255, a) &&
              p[3] == 255,
          "device px0 mixed");
    CHECK(p[pitch + 8] == blend_u8(255, 0, a) && p[pitch + 10] == blend_u8(0, 255, a),
          "device interior mixed");
    NvBufSurfaceUnMap(dst, 0, 0);

    uint32_t skip = 0;
    bp.perform_blending = &skip;
    CHECK(fill_gray8_mapped(alpha, 0) == 0, "fill alpha zero for device skip");
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "device skip blend");
    CHECK(NvBufSurfaceSyncForCpu(dst, 0, -1) == 0, "sync skipped dst");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map skipped dst");
    p = (uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
    CHECK(p[0] == 255 && p[1] == 0 && p[2] == 0, "device skip copies src0");
    NvBufSurfaceUnMap(dst, 0, 0);
    bp.perform_blending = NULL;

    NvBufSurfTransformConfigParams bad_cfg = {0};
    bad_cfg.compute_mode = NvBufSurfTransformCompute_GPU;
    bad_cfg.gpu_id = 99;
    CHECK(NvBufSurfTransformSetSessionParams(&bad_cfg) == NvBufSurfTransformError_Success,
          "set invalid GPU session");
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) !=
              NvBufSurfTransformError_Success,
          "invalid GPU cannot host fallback");
    bad_cfg.gpu_id = 0;
    CHECK(NvBufSurfTransformSetSessionParams(&bad_cfg) == NvBufSurfTransformError_Success,
          "restore GPU session");
    NvBufSurfaceDestroy(src0);
    NvBufSurfaceDestroy(src1);
    NvBufSurfaceDestroy(alpha);
    NvBufSurfaceDestroy(dst);
}

static void test_composite_blend_scaled_device(void)
{
    NvBufSurface *src0 = make(2, 2, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_DEVICE);
    NvBufSurface *src1 = make(2, 2, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_DEVICE);
    NvBufSurface *alpha = make(2, 2, NVBUF_COLOR_FORMAT_GRAY8, NVBUF_MEM_CUDA_DEVICE);
    NvBufSurface *dst = make(4, 4, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_DEVICE);
    CHECK(src0 && src1 && alpha && dst, "scaled device allocation");
    if (!src0 || !src1 || !alpha || !dst) {
        destroy4(src0, src1, alpha, dst);
        return;
    }
    CHECK(fill_rgba_mapped(src0, 200, 0, 0, 255) == 0, "scaled device src0");
    CHECK(fill_rgba_mapped(src1, 0, 0, 100, 255) == 0, "scaled device src1");
    CHECK(fill_gray8_mapped(alpha, 128) == 0, "scaled device alpha");
    NvBufSurfTransformCompositeBlendParams bp = {0};
    bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
    bp.input_buf_count = 1;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "device 2x2 to 4x4 blend");
    CHECK(NvBufSurfaceSyncForCpu(dst, 0, -1) == 0, "sync scaled device");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map scaled device");
    uint8_t *p = (uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
    uint32_t pitch = dst->surfaceList[0].planeParams.pitch[0];
    CHECK(p[0] == blend_u8(200, 0, 128) && p[2] == blend_u8(0, 100, 128) &&
              p[3 * pitch + 3 * 4] == blend_u8(200, 0, 128),
          "scaled device blended corners");
    NvBufSurfaceUnMap(dst, 0, 0);

    CHECK(NvBufSurfaceMap(src0, 0, -1, NVBUF_MAP_READ_WRITE) == 0, "map bilinear device source");
    uint8_t *s = (uint8_t *)src0->surfaceList[0].mappedAddr.addr[0];
    uint32_t sp = src0->surfaceList[0].planeParams.pitch[0];
    s[0] = 0;
    s[4] = 100;
    s[sp] = 200;
    s[sp + 4] = 255;
    NvBufSurfaceUnMap(src0, 0, -1);
    CHECK(NvBufSurfaceSyncForDevice(src0, 0, -1) == 0, "sync bilinear source");
    CHECK(fill_gray8_mapped(alpha, 255) == 0, "bilinear full alpha");
    bp.composite_blend_flag |= NVBUFSURF_TRANSFORM_COMPOSITE_FILTER;
    bp.composite_blend_filter = NvBufSurfTransformInter_Bilinear;
    CHECK(NvBufSurfTransformCompositeBlend(src0, src1, alpha, dst, &bp) ==
              NvBufSurfTransformError_Success,
          "device bilinear blend");
    CHECK(NvBufSurfaceSyncForCpu(dst, 0, -1) == 0, "sync bilinear device");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map bilinear device");
    p = (uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
    CHECK(p[pitch + 4] >= 71 && p[pitch + 4] <= 73, "device bilinear interior");
    NvBufSurfaceUnMap(dst, 0, 0);
    destroy4(src0, src1, alpha, dst);
}

/* GRAY8 is luma: GStreamer negotiates GRAY8 as full range with the BT.601 matrix
 * (colorimetry 1:4:0:0), Y = 0.299 R + 0.587 G + 0.114 B. The HIP blend kernel
 * and the HIP perform_blending = 0 copy both store it. */
static void test_composite_blend_gray8_luma_device(void)
{
    static const uint8_t colours[][3] = {{255, 0, 0}, {0, 255, 0}, {0, 0, 255}, {40, 200, 90}};
    NvBufSurface *src0 = make(4, 2, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_DEVICE);
    NvBufSurface *alpha = make(4, 2, NVBUF_COLOR_FORMAT_GRAY8, NVBUF_MEM_CUDA_DEVICE);
    NvBufSurface *dst = make(4, 2, NVBUF_COLOR_FORMAT_GRAY8, NVBUF_MEM_CUDA_DEVICE);
    NvBufSurfTransform_ColorParams bg;
    CHECK(src0 && alpha && dst, "gray8 device allocation");
    if (!src0 || !alpha || !dst) {
        destroy4(src0, alpha, dst, NULL);
        return;
    }
    memset(&bg, 0, sizeof(bg));
    CHECK(fill_gray8_mapped(alpha, 255) == 0, "gray8 device alpha");
    for (size_t c = 0; c < sizeof(colours) / sizeof(colours[0]); c++) {
        uint8_t r = colours[c][0], g = colours[c][1], b = colours[c][2];
        double luma = 0.299 * r + 0.587 * g + 0.114 * b;
        for (uint32_t perform = 0; perform < 2; perform++) {
            NvBufSurfTransformCompositeBlendParams bp = {0};
            char msg[80];
            CHECK(fill_rgba_mapped(src0, r, g, b, 255) == 0, "gray8 device src0");
            CHECK(fill_gray8_mapped(dst, 7) == 0, "gray8 device dst");
            bp.composite_blend_flag = NVBUFSURF_TRANSFORM_BLEND;
            bp.color_bg = &bg;
            bp.perform_blending = &perform;
            CHECK(NvBufSurfTransformCompositeBlend(src0, NULL, alpha, dst, &bp) ==
                      NvBufSurfTransformError_Success,
                  "gray8 device blend");
            CHECK(NvBufSurfaceSyncForCpu(dst, 0, -1) == 0, "sync gray8 device");
            CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map gray8 device");
            uint8_t got = ((uint8_t *)dst->surfaceList[0].mappedAddr.addr[0])[1];
            snprintf(msg, sizeof msg, "device RGB %u,%u,%u -> GRAY8 luma (%s, got %u)", r, g, b,
                     perform ? "blend" : "copy", got);
            CHECK(got >= luma - 1.0 && got <= luma + 1.0, msg);
            NvBufSurfaceUnMap(dst, 0, 0);
        }
    }
    destroy4(src0, alpha, dst, NULL);
}

#ifdef __HIP_PLATFORM_AMD__
static int arch_matches(const char *got, const char *want)
{
    size_t n;
    if (!got || !want || !want[0])
        return 0;
    n = strlen(want);
    if (strncmp(got, want, n) != 0)
        return 0;
    return got[n] == '\0' || got[n] == ':';
}

static NvBufSurface *make_gpu(uint32_t w, uint32_t h, NvBufSurfaceColorFormat fmt, uint32_t batch,
                              uint32_t gpu, int contig)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.gpuId = gpu;
    p.width = w;
    p.height = h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    p.isContiguous = contig ? true : false;
    if (NvBufSurfaceCreate(&s, batch, &p) != 0)
        return NULL;
    s->numFilled = batch; /* created surfaces start empty (nvbufsurface.h) */
    return s;
}

static int set_gpu(int gpu)
{
    NvBufSurfTransformConfigParams cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.compute_mode = NvBufSurfTransformCompute_GPU;
    cfg.gpu_id = gpu;
    return NvBufSurfTransformSetSessionParams(&cfg) == NvBufSurfTransformError_Success ? 0 : -1;
}

static int copy_hip(void *dst, const void *src, size_t n, enum hipMemcpyKind kind, int gpu)
{
    if (hipSetDevice(gpu) != hipSuccess)
        return -1;
    return hipMemcpy(dst, src, n, kind) == hipSuccess ? 0 : -1;
}

static int ptr_on_device(void *ptr, int ordinal)
{
    hipPointerAttribute_t attr;
    memset(&attr, 0, sizeof(attr));
    if (!ptr || hipPointerGetAttributes(&attr, ptr) != hipSuccess)
        return 0;
    return attr.type == hipMemoryTypeDevice && attr.device == ordinal;
}

/* ROCm 7.2 does not store the importing ordinal on hipExternalMemoryGetMappedBuffer,
 * so hipPointerGetAttributes.device stays 0 for VA/DMABUF. The type is still device
 * memory; the round-trip on this ordinal is the execution proof. */
static int ptr_is_device_mem(void *ptr)
{
    hipPointerAttribute_t attr;
    memset(&attr, 0, sizeof(attr));
    if (!ptr || hipPointerGetAttributes(&attr, ptr) != hipSuccess)
        return 0;
    return attr.type == hipMemoryTypeDevice;
}

static void test_require_matrix(int ordinal)
{
    NvBufSurface *src = make_gpu(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1, (uint32_t)ordinal, 1);
    NvBufSurface *dst = make_gpu(8, 8, NVBUF_COLOR_FORMAT_BGR, 1, (uint32_t)ordinal, 1);
    uint8_t *host;
    uint32_t pitch, x, y;
    int cur = -1;
    NvBufSurfTransform_Inter filters[5] = {
        NvBufSurfTransformInter_Nearest, NvBufSurfTransformInter_Bilinear,
        NvBufSurfTransformInter_Algo1, NvBufSurfTransformInter_Algo2,
        NvBufSurfTransformInter_Algo3};
    int expect_r[4] = {0, 64, 52, 52};
    int i;
    CHECK(src && dst, "linear device alloc");
    if (!src || !dst) {
        destroy4(src, dst, NULL, NULL);
        return;
    }
    CHECK(ptr_on_device(src->surfaceList[0].dataPtr, ordinal), "src is device memory");
    CHECK(set_gpu(ordinal) == 0, "session ordinal");
    host = calloc(1, src->surfaceList[0].dataSize);
    CHECK(host != NULL, "host step");
    pitch = src->surfaceList[0].planeParams.pitch[0];
    for (y = 0; y < 4; y++) {
        for (x = 0; x < 4; x++) {
            uint8_t *px = host + (size_t)y * pitch + (size_t)x * 4;
            px[0] = x < 2 ? 0 : 255;
            px[1] = 0;
            px[2] = 20;
            px[3] = x < 2 ? 37 : 200;
        }
    }
    CHECK(copy_hip(src->surfaceList[0].dataPtr, host, src->surfaceList[0].dataSize,
                   hipMemcpyHostToDevice, ordinal) == 0,
          "upload step");
    free(host);
    for (i = 0; i < 5; i++) {
        NvBufSurfTransformParams tp;
        uint8_t *back;
        uint8_t *px;
        memset(&tp, 0, sizeof(tp));
        tp.transform_flag = NVBUFSURF_TRANSFORM_FILTER;
        tp.transform_filter = filters[i];
        CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Success, "gpu filter");
        if (i == 0) {
            CHECK(hipGetDevice(&cur) == hipSuccess && cur == ordinal, "dispatch stayed on ordinal");
        }
        back = calloc(1, dst->surfaceList[0].dataSize);
        CHECK(back != NULL, "readback");
        CHECK(copy_hip(back, dst->surfaceList[0].dataPtr, dst->surfaceList[0].dataSize,
                       hipMemcpyDeviceToHost, ordinal) == 0,
              "download bgr");
        px = back + 3 * 3;
        CHECK(px[0] == 20, "gpu b channel");
        if (filters[i] == NvBufSurfTransformInter_Algo3)
            CHECK(px[2] > 25 && px[2] < 60 && px[2] != 64, "gpu lanczos");
        else
            CHECK(px[2] == (uint8_t)expect_r[i], "gpu filter red");
        free(back);
    }

    {
        NvBufSurfTransformParams tp;
        uint8_t *back = calloc(1, dst->surfaceList[0].dataSize);
        uint8_t *px;
        memset(back, 9, dst->surfaceList[0].dataSize);
        CHECK(copy_hip(dst->surfaceList[0].dataPtr, back, dst->surfaceList[0].dataSize,
                       hipMemcpyHostToDevice, ordinal) == 0,
              "sentinel upload");
        CHECK(set_gpu(99) == 0, "invalid gpu session");
        memset(&tp, 0, sizeof(tp));
        CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Execution_Error,
              "invalid gpu is execution error");
        CHECK(copy_hip(back, dst->surfaceList[0].dataPtr, dst->surfaceList[0].dataSize,
                       hipMemcpyDeviceToHost, ordinal) == 0,
              "sentinel download");
        px = back;
        CHECK(px[0] == 9, "invalid gpu did not write");
        free(back);
        CHECK(set_gpu(ordinal) == 0, "restore ordinal");
    }
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);

    src = make_gpu(4, 4, NVBUF_COLOR_FORMAT_GRAY8, 1, (uint32_t)ordinal, 1);
    dst = make_gpu(2, 2, NVBUF_COLOR_FORMAT_GRAY8, 1, (uint32_t)ordinal, 1);
    CHECK(src && dst, "area alloc");
    if (src && dst) {
        NvBufSurfTransformParams tp;
        uint8_t *host = calloc(1, src->surfaceList[0].dataSize);
        uint8_t *back;
        pitch = src->surfaceList[0].planeParams.pitch[0];
        for (y = 0; y < 4; y++)
            for (x = 0; x < 4; x++)
                host[(size_t)y * pitch + x] = ((x + y) & 1u) ? 255 : 0;
        CHECK(copy_hip(src->surfaceList[0].dataPtr, host, src->surfaceList[0].dataSize,
                       hipMemcpyHostToDevice, ordinal) == 0,
              "upload checker");
        free(host);
        memset(&tp, 0, sizeof(tp));
        tp.transform_flag = NVBUFSURF_TRANSFORM_FILTER;
        tp.transform_filter = NvBufSurfTransformInter_Algo2;
        CHECK(NvBufSurfTransform(src, dst, &tp) == 0, "gpu area");
        back = calloc(1, dst->surfaceList[0].dataSize);
        CHECK(copy_hip(back, dst->surfaceList[0].dataPtr, dst->surfaceList[0].dataSize,
                       hipMemcpyDeviceToHost, ordinal) == 0,
              "download area");
        CHECK(back[0] >= 126 && back[0] <= 130, "gpu area average");
        free(back);
    }
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);

    src = make_gpu(5, 4, NVBUF_COLOR_FORMAT_GRAY8, 1, (uint32_t)ordinal, 1);
    dst = make_gpu(6, 8, NVBUF_COLOR_FORMAT_GRAY8, 1, (uint32_t)ordinal, 1);
    CHECK(src && dst, "flip alloc");
    if (src && dst) {
        NvBufSurfTransformRect sr = {.top = 1, .left = 1, .width = 3, .height = 2};
        NvBufSurfTransformRect dr = {.top = 1, .left = 1, .width = 4, .height = 6};
        NvBufSurfTransformParams tp;
        uint8_t *host = calloc(1, src->surfaceList[0].dataSize);
        uint8_t *back = calloc(1, dst->surfaceList[0].dataSize);
        uint32_t sp = src->surfaceList[0].planeParams.pitch[0];
        uint32_t dpitch = dst->surfaceList[0].planeParams.pitch[0];
        memset(host, 3, src->surfaceList[0].dataSize);
        for (y = 1; y <= 2; y++)
            for (x = 1; x <= 3; x++)
                host[(size_t)y * sp + x] = (uint8_t)(10 + 10 * (x - 1) + 30 * (y - 1));
        memset(back, 7, dst->surfaceList[0].dataSize);
        CHECK(copy_hip(src->surfaceList[0].dataPtr, host, src->surfaceList[0].dataSize,
                       hipMemcpyHostToDevice, ordinal) == 0,
              "upload flip");
        CHECK(copy_hip(dst->surfaceList[0].dataPtr, back, dst->surfaceList[0].dataSize,
                       hipMemcpyHostToDevice, ordinal) == 0,
              "upload exterior");
        memset(&tp, 0, sizeof(tp));
        tp.transform_flag =
            NVBUFSURF_TRANSFORM_CROP_SRC | NVBUFSURF_TRANSFORM_CROP_DST | NVBUFSURF_TRANSFORM_FLIP;
        tp.transform_flip = NvBufSurfTransform_Rotate90;
        tp.src_rect = &sr;
        tp.dst_rect = &dr;
        CHECK(NvBufSurfTransform(src, dst, &tp) == 0, "gpu rotate90");
        CHECK(copy_hip(back, dst->surfaceList[0].dataPtr, dst->surfaceList[0].dataSize,
                       hipMemcpyDeviceToHost, ordinal) == 0,
              "download flip");
        CHECK(back[1 * dpitch + 1] == 40, "gpu rotate90 pixel");
        CHECK(back[0] == 7, "gpu exterior");
        free(host);
        free(back);
    }
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);

    src = make_gpu(2, 2, NVBUF_COLOR_FORMAT_RGBA, 2, (uint32_t)ordinal, 1);
    dst = make_gpu(2, 2, NVBUF_COLOR_FORMAT_BGR, 2, (uint32_t)ordinal, 1);
    CHECK(src && dst, "batch alloc");
    if (src && dst) {
        NvBufSurfTransformParams tp;
        uint8_t *hs = calloc(1, src->surfaceList[0].dataSize);
        uint8_t *hd = calloc(1, dst->surfaceList[1].dataSize);
        uint8_t *back = calloc(1, dst->surfaceList[1].dataSize);
        hs[0] = 90;
        hs[1] = 40;
        hs[2] = 10;
        hs[3] = 77;
        memset(hd, 9, dst->surfaceList[1].dataSize);
        CHECK(copy_hip(src->surfaceList[0].dataPtr, hs, src->surfaceList[0].dataSize,
                       hipMemcpyHostToDevice, ordinal) == 0,
              "upload slot0");
        CHECK(copy_hip(dst->surfaceList[1].dataPtr, hd, dst->surfaceList[1].dataSize,
                       hipMemcpyHostToDevice, ordinal) == 0,
              "upload slot1 sentinel");
        src->numFilled = 1;
        memset(&tp, 0, sizeof(tp));
        CHECK(NvBufSurfTransform(src, dst, &tp) == 0, "gpu partial batch");
        CHECK(dst->numFilled == 1, "gpu batch count");
        CHECK(copy_hip(back, dst->surfaceList[0].dataPtr, dst->surfaceList[0].dataSize,
                       hipMemcpyDeviceToHost, ordinal) == 0,
              "download slot0");
        CHECK(back[0] == 10 && back[1] == 40 && back[2] == 90, "gpu slot0 bgr");
        CHECK(copy_hip(back, dst->surfaceList[1].dataPtr, dst->surfaceList[1].dataSize,
                       hipMemcpyDeviceToHost, ordinal) == 0,
              "download slot1");
        CHECK(back[0] == 9, "gpu slot1 untouched");
        free(hs);
        free(hd);
        free(back);
    }
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);

    src = make_gpu(8, 8, NVBUF_COLOR_FORMAT_RGBA, 1, (uint32_t)ordinal, 0);
    dst = make_gpu(8, 8, NVBUF_COLOR_FORMAT_RGBA, 1, (uint32_t)ordinal, 0);
    CHECK(src && dst && src->memType == NVBUF_MEM_CUDA_DEVICE, "va alloc");
    if (src && dst) {
        NvBufSurfTransformParams tp;
        CHECK(NvBufSurfaceMap(src, 0, -1, NVBUF_MAP_READ_WRITE) == 0, "va map");
        if (src->surfaceList[0].mappedAddr.addr[0]) {
            uint8_t *p = (uint8_t *)src->surfaceList[0].mappedAddr.addr[0];
            uint32_t sp = src->surfaceList[0].planeParams.pitch[0];
            p[sp + 4] = 11;
            p[sp + 5] = 22;
            p[sp + 6] = 33;
            p[sp + 7] = 44;
        }
        CHECK(NvBufSurfaceUnMap(src, 0, -1) == 0, "va unmap");
        CHECK(ptr_is_device_mem(src->surfaceList[0].dataPtr), "va hip pointer");
        memset(&tp, 0, sizeof(tp));
        CHECK(NvBufSurfTransform(src, dst, &tp) == 0, "va round trip");
        CHECK(hipGetDevice(&cur) == hipSuccess && cur == ordinal, "va dispatch ordinal");
        CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "va read");
        if (dst->surfaceList[0].mappedAddr.addr[0]) {
            uint8_t *p = (uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
            uint32_t sp = dst->surfaceList[0].planeParams.pitch[0];
            CHECK(p[sp + 4] == 11 && p[sp + 5] == 22 && p[sp + 6] == 33 && p[sp + 7] == 44,
                  "va pixels");
        }
        NvBufSurfaceUnMap(dst, 0, 0);
    }
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);

    /* VA/DMABUF import must run the scale/convert kernel, not only identity copy. */
    src = make_gpu(4, 4, NVBUF_COLOR_FORMAT_RGBA, 1, (uint32_t)ordinal, 0);
    dst = make_gpu(8, 8, NVBUF_COLOR_FORMAT_BGRA, 1, (uint32_t)ordinal, 0);
    CHECK(src && dst, "va scale/convert alloc");
    if (src && dst) {
        NvBufSurfTransformParams tp;
        uint32_t row, col;
        CHECK(ptr_is_device_mem(src->surfaceList[0].dataPtr) &&
                  ptr_is_device_mem(dst->surfaceList[0].dataPtr),
              "va scale/convert pointers are device memory");
        CHECK(NvBufSurfaceMap(src, 0, 0, NVBUF_MAP_READ_WRITE) == 0, "va scale/convert map src");
        if (src->surfaceList[0].mappedAddr.addr[0]) {
            uint8_t *p = (uint8_t *)src->surfaceList[0].mappedAddr.addr[0];
            uint32_t sp = src->surfaceList[0].planeParams.pitch[0];
            for (row = 0; row < 4; row++)
                for (col = 0; col < 4; col++) {
                    uint8_t *px = p + (size_t)row * sp + col * 4;
                    px[0] = col < 2 ? 80 : 200;
                    px[1] = 40;
                    px[2] = 30;
                    px[3] = 55;
                }
        }
        CHECK(NvBufSurfaceUnMap(src, 0, 0) == 0, "va scale/convert unmap src");
        CHECK(NvBufSurfaceSyncForDevice(src, 0, -1) == 0, "va scale/convert sync src");
        memset(&tp, 0, sizeof(tp));
        tp.transform_flag = NVBUFSURF_TRANSFORM_FILTER;
        tp.transform_filter = NvBufSurfTransformInter_Nearest;
        CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Success,
              "va imported scale/convert dispatch");
        CHECK(hipGetDevice(&cur) == hipSuccess && cur == ordinal,
              "va scale/convert stayed on ordinal");
        CHECK(NvBufSurfaceSyncForCpu(dst, 0, -1) == 0, "va scale/convert sync dst");
        CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "va scale/convert map dst");
        if (dst->surfaceList[0].mappedAddr.addr[0]) {
            uint8_t *p = (uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
            uint32_t dp = dst->surfaceList[0].planeParams.pitch[0];
            const uint8_t *left = p + 3 * dp + 3 * 4;
            const uint8_t *right = p + 3 * dp + 4 * 4;
            CHECK(left[0] == 30 && left[1] == 40 && left[2] == 80 && left[3] == 55,
                  "va left scaled BGRA pixel");
            CHECK(right[0] == 30 && right[1] == 40 && right[2] == 200 && right[3] == 55,
                  "va right scaled BGRA pixel");
        }
        NvBufSurfaceUnMap(dst, 0, 0);
    }
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
}

static int run_required(int ordinal, const char *arch)
{
    hipDeviceProp_t prop;
    int n = 0;
    printf("command: test_nvbufsurftransform_gpu --require-device %d --expect-arch %s\n", ordinal,
           arch);
    if (hipGetDeviceCount(&n) != hipSuccess || ordinal < 0 || ordinal >= n) {
        fprintf(stderr, "FAIL require-device: ordinal %d count %d\n", ordinal, n);
        return 1;
    }
    if (hipGetDeviceProperties(&prop, ordinal) != hipSuccess ||
        !arch_matches(prop.gcnArchName, arch)) {
        fprintf(stderr, "FAIL require-device: ordinal %d gfx '%s' wanted '%s'\n", ordinal,
                prop.gcnArchName, arch);
        return 1;
    }
    printf("device %d name=%s gfx=%s\n", ordinal, prop.name, prop.gcnArchName);
    g_fail = 0;
    test_require_matrix(ordinal);
    NvBufSurfTransformSetDefaultSession();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvbufsurftransform gpu require-device: ok\n");
    return 0;
}
#endif

int main(int argc, char **argv)
{
#ifdef __HIP_PLATFORM_AMD__
    int ordinal = -1;
    const char *arch = NULL;
    int i;
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--require-device") == 0 && i + 1 < argc)
            ordinal = atoi(argv[++i]);
        else if (strcmp(argv[i], "--expect-arch") == 0 && i + 1 < argc)
            arch = argv[++i];
        else {
            fprintf(stderr, "usage: %s [--require-device N --expect-arch gfx####]\n", argv[0]);
            return 2;
        }
    }
    if (ordinal >= 0) {
        if (!arch) {
            fprintf(stderr, "FAIL --require-device needs --expect-arch\n");
            return 2;
        }
        return run_required(ordinal, arch);
    }
#else
    (void)argc;
    (void)argv;
#endif
    if (hip_device_count() <= 0) {
        printf("SKIP no HIP device\n");
        return 0;
    }

    NvBufSurfTransformConfigParams cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.compute_mode = NvBufSurfTransformCompute_GPU;
    cfg.gpu_id = 0;
    CHECK(NvBufSurfTransformSetSessionParams(&cfg) == NvBufSurfTransformError_Success, "session");

    NvBufSurface *src = make(64, 64, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_SYSTEM);
    NvBufSurface *dst = make(128, 128, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_SYSTEM);
    CHECK(src && dst, "sys alloc");
    CHECK(NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map");
    uint8_t *p = (uint8_t *)src->surfaceList[0].mappedAddr.addr[0];
    uint32_t pitch = src->surfaceList[0].planeParams.pitch[0];
    for (uint32_t y = 0; y < 64; y++)
        for (uint32_t x = 0; x < 64; x++) {
            uint8_t *px = p + y * pitch + x * 4;
            px[0] = 240;
            px[1] = 16;
            px[2] = 32;
            px[3] = 255;
        }
    NvBufSurfaceUnMap(src, -1, -1);

    NvBufSurfTransformParams tp;
    memset(&tp, 0, sizeof(tp));
    tp.transform_flag = NVBUFSURF_TRANSFORM_FILTER;
    tp.transform_filter = NvBufSurfTransformInter_Bilinear;
    CHECK(NvBufSurfTransform(src, dst, &tp) == NvBufSurfTransformError_Success, "gpu scale");
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map dst");
    uint8_t *d = (uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
    CHECK(d[0] > 200 && d[1] < 40 && d[2] < 50, "scaled red-ish");
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);

    NvBufSurface *dsrc = make(320, 240, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_DEVICE);
    NvBufSurface *ddst = make(320, 240, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_CUDA_DEVICE);
    if (!dsrc || !ddst) {
        printf("SKIP CUDA_DEVICE alloc (no VA/HIP surface)\n");
        if (dsrc)
            NvBufSurfaceDestroy(dsrc);
        if (ddst)
            NvBufSurfaceDestroy(ddst);
    }
    else {
        CHECK(NvBufSurfaceMap(dsrc, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map device");
        CHECK(NvBufSurfaceMemSet(dsrc, 0, -1, 0) == 0, "clear");
        uint8_t *dp = (uint8_t *)dsrc->surfaceList[0].mappedAddr.addr[0];
        uint32_t dpp = dsrc->surfaceList[0].planeParams.pitch[0];
        for (uint32_t y = 0; y < 240; y++)
            for (uint32_t x = 0; x < 320; x++) {
                uint8_t *px = dp + y * dpp + x * 4;
                px[0] = 10;
                px[1] = 200;
                px[2] = 11;
                px[3] = 255;
            }
        NvBufSurfaceUnMap(dsrc, -1, -1);
        memset(&tp, 0, sizeof(tp));
        CHECK(NvBufSurfTransform(dsrc, ddst, &tp) == NvBufSurfTransformError_Success, "va hip");
        CHECK(NvBufSurfaceMap(ddst, 0, 0, NVBUF_MAP_READ) == 0, "map out");
        uint8_t *out = (uint8_t *)ddst->surfaceList[0].mappedAddr.addr[0];
        CHECK(out[1] > 150, "device green");
        NvBufSurfaceDestroy(dsrc);
        NvBufSurfaceDestroy(ddst);
    }

    NvBufSurface *bigs = make(1920, 1080, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_SYSTEM);
    NvBufSurface *bigd = make(1280, 720, NVBUF_COLOR_FORMAT_RGBA, NVBUF_MEM_SYSTEM);
    if (bigs && bigd) {
        CHECK(NvBufSurfaceMap(bigs, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map 1080");
        CHECK(NvBufSurfaceMemSet(bigs, 0, -1, 80) == 0, "fill");
        NvBufSurfaceUnMap(bigs, -1, -1);
        memset(&tp, 0, sizeof(tp));
        tp.transform_flag = NVBUFSURF_TRANSFORM_FILTER;
        tp.transform_filter = NvBufSurfTransformInter_Bilinear;
        double t0 = now_ms();
        CHECK(NvBufSurfTransform(bigs, bigd, &tp) == NvBufSurfTransformError_Success, "1080p");
        double ms = now_ms() - t0;
        printf("gpu 1920x1080→1280x720 RGBA bilinear: %.3f ms\n", ms);
        NvBufSurfaceDestroy(bigs);
        NvBufSurfaceDestroy(bigd);
    }

    test_composite_blend_cuda_device();
    test_composite_blend_scaled_device();
    test_composite_blend_gray8_luma_device();

    NvBufSurfTransformSetDefaultSession();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvbufsurftransform gpu: ok\n");
    return 0;
}
