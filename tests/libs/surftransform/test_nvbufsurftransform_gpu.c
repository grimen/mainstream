/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU path for NvBufSurfTransform. SKIP when no HIP device (cpu-ci).
 * Contract: compute_mode=GPU runs HIP; result matches host solid-fill/scale.
 * CompositeBlend: two RGBA CUDA_DEVICE + GRAY8 alpha → blended dest.
 */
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
    NvBufSurfaceDestroy(src0);
    NvBufSurfaceDestroy(src1);
    NvBufSurfaceDestroy(alpha);
    NvBufSurfaceDestroy(dst);
}

int main(void)
{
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

    NvBufSurfTransformSetDefaultSession();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvbufsurftransform gpu: ok\n");
    return 0;
}
