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

int main(void)
{
    if (hip_n() <= 0) {
        printf("SKIP no HIP device\n");
        return 0;
    }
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
