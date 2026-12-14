/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "nvbufsurface.h"
#include "nvds_roi_gather.h"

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

/* CPU maps per surface while a gather runs. NvBufSurfaceMap may shadow a
 * device-only surface on the host, so "no host fallback" is observed as the
 * gather itself never mapping a device surface. */
static const NvBufSurface *g_watch[2];
static int g_watch_maps[2], g_watching, g_fail_map;
int __real_NvBufSurfaceMap(NvBufSurface *, int, int, NvBufSurfaceMemMapFlags);
int __wrap_NvBufSurfaceMap(NvBufSurface *s, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (g_fail_map)
        return -1;
    for (int i = 0; g_watching && i < 2; i++)
        if (s == g_watch[i])
            g_watch_maps[i]++;
    return __real_NvBufSurfaceMap(s, index, plane, type);
}
static int gather_watched(NvBufSurface *src, uint32_t index, const NvDsRoiBox *rois, uint32_t n,
                          NvBufSurface *dst, int bilinear)
{
    g_watch[0] = src;
    g_watch[1] = dst;
    g_watch_maps[0] = g_watch_maps[1] = 0;
    g_watching = 1;
    int rc = nvds_roi_gather(src, index, rois, n, dst, bilinear);
    g_watching = 0;
    return rc;
}

static int hip_n(void)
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

#ifdef __HIP_PLATFORM_AMD__
static void test_device_batch(int bilinear)
{
    NvBufSurface *src = NULL, *dst = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = 4;
    p.height = 4;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    p.isContiguous = 1; /* Force linear HIP storage, not CPU-mappable VA storage. */
    CHECK(NvBufSurfaceCreate(&src, 2, &p) == 0, "device source batch");
    p.width = 5;
    p.height = 3;
    CHECK(NvBufSurfaceCreate(&dst, 3, &p) == 0, "device destination batch");
    if (!src || !dst)
        goto cleanup;

    uint8_t host[4 * 4 * 4];
    memset(host, 0, sizeof(host));
    const uint8_t one[4] = {17, 93, 151, 77};
    const uint8_t two[4] = {211, 31, 57, 199};
    memcpy(host + (1 * 4 + 1) * 4, one, 4);
    memcpy(host + (2 * 4 + 2) * 4, two, 4);
    const uint8_t corners[4][4] = {
        {0, 40, 80, 120}, {40, 80, 120, 160}, {80, 120, 160, 200}, {120, 160, 200, 240}};
    memcpy(host + (2 * 4 + 0) * 4, corners[0], 4);
    memcpy(host + (2 * 4 + 1) * 4, corners[1], 4);
    memcpy(host + (3 * 4 + 0) * 4, corners[2], 4);
    memcpy(host + (3 * 4 + 1) * 4, corners[3], 4);
    NvBufSurfaceParams *sp = &src->surfaceList[1];
    CHECK(hipMemcpy2D(sp->dataPtr, sp->planeParams.pitch[0], host, 16, 16, 4,
                      hipMemcpyHostToDevice) == hipSuccess,
          "upload selected source batch item");
    NvDsRoiBox rois[3] = {{1, 1, 1, 1}, {2, 2, 1, 1}, {0, 2, 2, 2}};
    CHECK(gather_watched(src, 1, rois, 3, dst, bilinear) == 0,
          "device-to-device packed ROI gather");
    CHECK(g_watch_maps[0] == 0, "source is read on the device, with no host fallback");
    CHECK(g_watch_maps[1] == 0, "destination is written on the device, with no host fallback");
    for (int i = 0; i < 3; i++) {
        uint8_t result[5 * 3 * 4];
        NvBufSurfaceParams *dp = &dst->surfaceList[i];
        CHECK(hipMemcpy2D(result, 20, dp->dataPtr, dp->planeParams.pitch[0], 20, 3,
                          hipMemcpyDeviceToHost) == hipSuccess,
              "download packed device ROI");
        if (i < 2) {
            const uint8_t *want = i == 0 ? one : two;
            for (int pixel = 0; pixel < 15; pixel++)
                CHECK(memcmp(result + pixel * 4, want, 4) == 0,
                      "every output pixel equals the selected crop pixel");
        }
        else {
            const uint8_t center_bilinear[4] = {60, 100, 140, 180};
            const uint8_t *want = bilinear ? center_bilinear : corners[0];
            CHECK(memcmp(result + (1 * 5 + 2) * 4, want, 4) == 0,
                  "center pixel follows bilinear or nearest crop sampling");
        }
    }
cleanup:
    if (src)
        NvBufSurfaceDestroy(src);
    if (dst)
        NvBufSurfaceDestroy(dst);
}

static void test_mixed_memory(int source_device)
{
    NvBufSurface *src = NULL, *dst = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = 4;
    p.height = 4;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = source_device ? NVBUF_MEM_CUDA_DEVICE : NVBUF_MEM_SYSTEM;
    p.isContiguous = source_device;
    CHECK(NvBufSurfaceCreate(&src, 1, &p) == 0, "mixed source allocation");
    p.width = 5;
    p.height = 3;
    p.memType = source_device ? NVBUF_MEM_SYSTEM : NVBUF_MEM_CUDA_DEVICE;
    p.isContiguous = !source_device;
    CHECK(NvBufSurfaceCreate(&dst, 1, &p) == 0, "mixed destination allocation");
    if (!src || !dst)
        goto cleanup;

    uint8_t host[4 * 4 * 4] = {0};
    const uint8_t color[4] = {23, 87, 149, 203};
    memcpy(host + (1 * 4 + 1) * 4, color, 4);
    NvBufSurfaceParams *sp = &src->surfaceList[0];
    if (source_device) {
        CHECK(hipMemcpy2D(sp->dataPtr, sp->planeParams.pitch[0], host, 16, 16, 4,
                          hipMemcpyHostToDevice) == hipSuccess,
              "mixed device source upload");
    }
    else {
        CHECK(NvBufSurfaceMap(src, 0, 0, NVBUF_MAP_WRITE) == 0, "mixed host source map");
        uint8_t *mapped = (uint8_t *)sp->mappedAddr.addr[0];
        for (int y = 0; y < 4; y++)
            memcpy(mapped + (size_t)y * sp->planeParams.pitch[0], host + y * 16, 16);
        CHECK(NvBufSurfaceUnMap(src, 0, 0) == 0, "mixed host source unmap");
    }

    NvDsRoiBox roi = {1, 1, 1, 1};
    CHECK(gather_watched(src, 0, &roi, 1, dst, 1) == 0, "mixed host/device bilinear gather");
    CHECK(g_watch_maps[source_device ? 0 : 1] == 0,
          "the mixed device side is used on the device, with no CPU fallback");
    CHECK(g_watch_maps[source_device ? 1 : 0] > 0, "the mixed host side is mapped on the CPU");
    uint8_t result[5 * 3 * 4];
    NvBufSurfaceParams *dp = &dst->surfaceList[0];
    if (source_device) {
        CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "mixed host destination map");
        const uint8_t *mapped = (const uint8_t *)dp->mappedAddr.addr[0];
        for (int y = 0; y < 3; y++)
            memcpy(result + y * 20, mapped + (size_t)y * dp->planeParams.pitch[0], 20);
        CHECK(NvBufSurfaceUnMap(dst, 0, 0) == 0, "mixed host destination unmap");
    }
    else {
        CHECK(hipMemcpy2D(result, 20, dp->dataPtr, dp->planeParams.pitch[0], 20, 3,
                          hipMemcpyDeviceToHost) == hipSuccess,
              "mixed device destination download");
    }
    for (int pixel = 0; pixel < 15; pixel++)
        CHECK(memcmp(result + pixel * 4, color, 4) == 0, "mixed memory output matches source crop");

    /* Unreachable GPU id on a device surface must fail instead of falling back to CPU. */
    if (source_device) {
        uint32_t saved_gpu = src->gpuId;
        src->gpuId = 99;
        CHECK(nvds_roi_gather(src, 0, &roi, 1, dst, 1) == -1,
              "device gather with invalid gpuId fails without host fallback");
        src->gpuId = saved_gpu;

        /* Destination map failure after device source map unmaps the device source cleanly. */
        g_fail_map = 1;
        CHECK(nvds_roi_gather(src, 0, &roi, 1, dst, 1) == -1,
              "mixed device->host gather fails when host destination cannot map");
        g_fail_map = 0;
    }
cleanup:
    if (src)
        NvBufSurfaceDestroy(src);
    if (dst)
        NvBufSurfaceDestroy(dst);
}
#endif

int main(void)
{
    if (hip_n() <= 0) {
        printf("SKIP no HIP device\n");
        return 0;
    }
#ifdef __HIP_PLATFORM_AMD__
    test_device_batch(0);
    test_device_batch(1);
    test_mixed_memory(0);
    test_mixed_memory(1);
#endif
    NvBufSurface *src = NULL, *dst = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = 64;
    p.height = 64;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    CHECK(NvBufSurfaceCreate(&src, 1, &p) == 0, "src");
    p.width = 16;
    p.height = 16;
    CHECK(NvBufSurfaceCreate(&dst, 1, &p) == 0, "dst");
    CHECK(NvBufSurfaceMap(src, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map");
    uint8_t *sp = (uint8_t *)src->surfaceList[0].mappedAddr.addr[0];
    uint32_t pitch = src->surfaceList[0].planeParams.pitch[0];
    for (uint32_t y = 0; y < 64; y++)
        for (uint32_t x = 0; x < 64; x++) {
            uint8_t *px = sp + y * pitch + x * 4;
            px[0] = (x >= 16 && x < 48 && y >= 16 && y < 48) ? 220 : 5;
            px[1] = 5;
            px[2] = 5;
            px[3] = 255;
        }
    NvBufSurfaceUnMap(src, -1, -1);
    NvDsRoiBox roi;
    memset(&roi, 0, sizeof roi);
    roi.left = 16;
    roi.top = 16;
    roi.width = 32;
    roi.height = 32;
    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    CHECK(nvds_roi_gather(src, 0, &roi, 1, dst, 1) == 0, "gpu gather");
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (t1.tv_sec - t0.tv_sec) * 1000.0 + (t1.tv_nsec - t0.tv_nsec) / 1e6;
    CHECK(NvBufSurfaceMap(dst, 0, 0, NVBUF_MAP_READ) == 0, "map dst");
    uint8_t *d = (uint8_t *)dst->surfaceList[0].mappedAddr.addr[0];
    CHECK(d[0] > 150, "gathered red");
    printf("gpu roi-gather 32x32→16x16 RGBA bilinear: %.3f ms\n", ms);
    NvBufSurfaceDestroy(src);
    NvBufSurfaceDestroy(dst);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvds_roi_gather gpu: ok\n");
    return 0;
}
