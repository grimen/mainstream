/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * MAINSTREAM_CPU_NVMM_ALIAS=1 on a host with ROCm but no GPU: a device-memory
 * NvBufSurface is held in host memory and the CPU operations of
 * includes/nvbufsurface.h work on it. Without the opt-in, and for any HIP error
 * other than "no device", creation fails. hipGetDevice is replaced so the
 * result is the same on every host.
 */
#include <hip/hip_runtime_api.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvbufsurface.h"

static int failures;
#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr);                        \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)

static hipError_t device_status = hipErrorNoDevice;
hipError_t __wrap_hipGetDevice(int *device)
{
    (void)device;
    return device_status;
}

static NvBufSurface *create(NvBufSurfaceMemType type, bool contiguous)
{
    NvBufSurfaceCreateParams p = {0};
    p.width = 16;
    p.height = 8;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = type;
    p.isContiguous = contiguous;
    NvBufSurface *s = NULL;
    return NvBufSurfaceCreate(&s, 2, &p) == 0 ? s : NULL;
}

static void fill(NvBufSurface *s, int seed)
{
    CHECK(NvBufSurfaceMap(s, -1, -1, NVBUF_MAP_WRITE) == 0);
    for (uint32_t i = 0; i < s->batchSize; i++) {
        NvBufSurfaceParams *sp = &s->surfaceList[i];
        for (uint32_t p = 0; p < sp->planeParams.num_planes; p++)
            memset(sp->mappedAddr.addr[p], seed + (int)(i * 10 + p), sp->planeParams.psize[p]);
    }
    CHECK(NvBufSurfaceSyncForDevice(s, -1, -1) == 0);
    CHECK(NvBufSurfaceUnMap(s, -1, -1) == 0);
}

static void expect(NvBufSurface *s, int seed)
{
    CHECK(NvBufSurfaceMap(s, -1, -1, NVBUF_MAP_READ) == 0);
    CHECK(NvBufSurfaceSyncForCpu(s, -1, -1) == 0);
    for (uint32_t i = 0; i < s->batchSize; i++) {
        NvBufSurfaceParams *sp = &s->surfaceList[i];
        for (uint32_t p = 0; p < sp->planeParams.num_planes; p++) {
            const uint8_t *row = (const uint8_t *)sp->mappedAddr.addr[p] +
                                 (size_t)sp->planeParams.pitch[p] * (sp->planeParams.height[p] - 1);
            CHECK(row[0] == seed + (int)(i * 10 + p));
        }
    }
    CHECK(NvBufSurfaceUnMap(s, -1, -1) == 0);
}

static void alias_batches(void)
{
    const NvBufSurfaceMemType types[] = {NVBUF_MEM_DEFAULT, NVBUF_MEM_CUDA_DEVICE,
                                         NVBUF_MEM_CUDA_PINNED, NVBUF_MEM_CUDA_UNIFIED};
    for (unsigned t = 0; t < sizeof(types) / sizeof(types[0]); t++) {
        for (int contiguous = 0; contiguous < 2; contiguous++) {
            NvBufSurface *a = create(types[t], contiguous);
            NvBufSurface *b = create(types[t], !contiguous);
            NvBufSurface *sys = create(NVBUF_MEM_SYSTEM, false);
            CHECK(a && b && sys);
            if (a && b && sys) {
                /* The header defines DEFAULT as CUDA_DEVICE on a dGPU. */
                CHECK(a->memType ==
                      (types[t] == NVBUF_MEM_DEFAULT ? NVBUF_MEM_CUDA_DEVICE : types[t]));
                fill(a, 20);
                expect(a, 20);
                CHECK(NvBufSurfaceCopy(a, b) == 0);
                expect(b, 20);
                CHECK(NvBufSurfaceCopy(b, sys) == 0);
                expect(sys, 20);
                fill(sys, 60);
                CHECK(NvBufSurfaceCopy(sys, a) == 0);
                expect(a, 60);
                /* There is no device pointer to hand out. */
                CHECK(NvBufSurfaceMapCudaBuffer(a, -1) == -1);
            }
            if (a)
                CHECK(NvBufSurfaceDestroy(a) == 0);
            if (b)
                CHECK(NvBufSurfaceDestroy(b) == 0);
            if (sys)
                CHECK(NvBufSurfaceDestroy(sys) == 0);
        }
    }
}

int main(void)
{
    unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
    CHECK(create(NVBUF_MEM_CUDA_DEVICE, false) == NULL);
    setenv("MAINSTREAM_CPU_NVMM_ALIAS", "0", 1);
    CHECK(create(NVBUF_MEM_CUDA_DEVICE, false) == NULL);
    setenv("MAINSTREAM_CPU_NVMM_ALIAS", "1", 1);
    CHECK(create(NVBUF_MEM_SURFACE_ARRAY, false) == NULL);
    alias_batches();
    /* A failing GPU is an error, not a missing one. */
    device_status = hipErrorInvalidDevice;
    CHECK(create(NVBUF_MEM_CUDA_DEVICE, false) == NULL);
    if (failures)
        return 1;
    printf("PASS host alias surfaces\n");
    return 0;
}
