/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GPU path for NvBufSurfTransform. SKIP when no HIP device (cpu-ci).
 * Contract: compute_mode=GPU runs HIP; result matches host solid-fill/scale.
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

    NvBufSurfTransformSetDefaultSession();
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvbufsurftransform gpu: ok\n");
    return 0;
}
