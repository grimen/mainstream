/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Contract test for NvBufSurfaceSyncForCpu/Device on a real HIP/VA surface. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <hip/hip_runtime_api.h>
#include "nvbufsurface.h"

static int fail(const char *msg)
{
    fprintf(stderr, "FAIL AMD sync: %s\n", msg);
    return 1;
}

static int test_pinned(uint32_t gpu_id)
{
    NvBufSurfaceCreateParams p = {0};
    p.gpuId = gpu_id;
    p.width = 64;
    p.height = 64;
    p.colorFormat = NVBUF_COLOR_FORMAT_GRAY8;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_PINNED;
    NvBufSurface *s = NULL;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return fail("HIP pinned allocation unavailable");
    int rc = 1;
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    void *dev = NULL;
    if (!sp->dataPtr || hipSetDevice((int)gpu_id) != hipSuccess ||
        hipHostGetDevicePointer(&dev, sp->dataPtr, 0) != hipSuccess) {
        fail("HIP pinned device pointer");
        goto out;
    }
    uint8_t *cpu = sp->dataPtr;
    if (hipMemsetAsync(dev, 0x33, sp->dataSize, NULL) != hipSuccess ||
        NvBufSurfaceSyncForCpu(s, 0, 0) != 0 || cpu[0] != 0x33)
        fail("HIP write visible in pinned CPU memory after sync");
    else {
        cpu[0] = 0x44;
        uint8_t sample = 0;
        if (NvBufSurfaceSyncForDevice(s, 0, 0) != 0 ||
            hipMemcpy(&sample, dev, 1, hipMemcpyDeviceToHost) != hipSuccess || sample != 0x44)
            fail("pinned CPU write visible to HIP after sync");
        else
            rc = 0;
    }
out:
    if (NvBufSurfaceDestroy(s) != 0)
        rc = 1;
    return rc;
}

int main(void)
{
    NvBufSurfaceCreateParams p = {0};
    const char *gpu_env = getenv("MAINSTREAM_SYNC_GPU_ID");
    if (gpu_env) {
        char *end = NULL;
        unsigned long id = strtoul(gpu_env, &end, 10);
        if (!*gpu_env || *end || id > UINT32_MAX)
            return fail("invalid MAINSTREAM_SYNC_GPU_ID");
        p.gpuId = (uint32_t)id;
    }
    p.width = 64;
    p.height = 64;
    p.colorFormat = NVBUF_COLOR_FORMAT_GRAY8;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *s = NULL;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0) {
        if (getenv("MAINSTREAM_REQUIRE_AMD_SYNC"))
            return fail("VA/HIP allocation unavailable");
        puts("SKIP AMD sync: VA/HIP allocation unavailable");
        return 77;
    }
    int rc = 1;
    NvBufSurfaceParams *sp = &s->surfaceList[0];
    if (hipSetDevice((int)p.gpuId) != hipSuccess ||
        NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_READ_WRITE) != 0 ||
        NvBufSurfaceMapCudaBuffer(s, 0) != 0 || !sp->mappedAddr.cudaPtr ||
        !sp->mappedAddr.addr[0]) {
        fail("CPU and HIP mapping");
        goto out;
    }
    void *dev = sp->mappedAddr.cudaPtr;
    uint8_t *cpu = sp->mappedAddr.addr[0];
    if (hipMemsetAsync(dev, 0x5a, sp->dataSize, NULL) != hipSuccess ||
        NvBufSurfaceSyncForCpu(s, 0, 0) != 0 || cpu[0] != 0x5a || cpu[sp->pitch] != 0x5a) {
        fail("asynchronous HIP write visible to CPU after sync");
        goto out;
    }
    cpu[0] = 0xa5;
    cpu[sp->pitch] = 0xb6;
    uint8_t sample[2] = {0};
    if (NvBufSurfaceSyncForDevice(s, 0, 0) != 0 ||
        hipMemcpy(&sample[0], dev, 1, hipMemcpyDeviceToHost) != hipSuccess ||
        hipMemcpy(&sample[1], (uint8_t *)dev + sp->pitch, 1, hipMemcpyDeviceToHost) != hipSuccess ||
        sample[0] != 0xa5 || sample[1] != 0xb6) {
        fail("CPU write visible to HIP after sync");
        goto out;
    }
    puts("AMD sync: HIP to CPU and CPU to HIP passed");
    rc = 0;
out:
    (void)NvBufSurfaceUnMapCudaBuffer(s, 0);
    (void)NvBufSurfaceUnMap(s, 0, 0);
    if (NvBufSurfaceDestroy(s) != 0)
        rc = 1;
    if (rc == 0 && test_pinned(p.gpuId) != 0)
        rc = 1;
    return rc;
}
