/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#define _GNU_SOURCE
#include "nvbufsurface.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif

#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #x);                                   \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)
int main(int argc, char **argv)
{
    (void)argv;
    long page = sysconf(_SC_PAGESIZE);
    CHECK(page > (long)sizeof(NvBufSurface));
    unsigned char *region =
        mmap(NULL, (size_t)page * 2, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(region != MAP_FAILED);
    CHECK(mprotect(region + page, (size_t)page, PROT_NONE) == 0);
    NvBufSurface *surface = (NvBufSurface *)(region + page - sizeof(NvBufSurface));
    NvBufSurfaceParams plane = {0};
    unsigned char pixels[64] = {0};
    memset(surface, 0, sizeof(*surface));
    surface->batchSize = surface->numFilled = 1;
    surface->memType = NVBUF_MEM_SYSTEM;
    surface->surfaceList = &plane;
    plane.width = plane.height = 4;
    plane.pitch = 16;
    plane.dataSize = sizeof pixels;
    plane.dataPtr = pixels;
    plane.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    plane.layout = NVBUF_LAYOUT_PITCH;
    plane.planeParams.num_planes = 1;
    plane.planeParams.width[0] = plane.planeParams.height[0] = 4;
    plane.planeParams.pitch[0] = 16;
    plane.planeParams.bytesPerPix[0] = 4;
    plane.planeParams.psize[0] = sizeof pixels;
#ifdef HAVE_HIP
    void *device = NULL;
    if (argc > 1) {
        CHECK(hipSetDevice(0) == hipSuccess);
        CHECK(hipMalloc(&device, sizeof pixels) == hipSuccess);
        CHECK(hipMemset(device, 0x5a, sizeof pixels) == hipSuccess);
        surface->memType = NVBUF_MEM_CUDA_DEVICE;
        plane.dataPtr = device;
    }
#else
    CHECK(argc == 1);
#endif
    /* This object ends at an inaccessible page: no private allocation tail exists. */
    CHECK(NvBufSurfaceMap(surface, 0, 0, NVBUF_MAP_READ) == -1);
    CHECK(NvBufSurfaceUnMap(surface, 0, 0) == -1);
    CHECK(NvBufSurfaceMapCudaBuffer(surface, 0) == -1);
    CHECK(NvBufSurfaceUnMapCudaBuffer(surface, 0) == -1);
    CHECK(NvBufSurfaceSyncForCpu(surface, 0, 0) == -1);
    CHECK(NvBufSurfaceSyncForDevice(surface, 0, 0) == -1);
    CHECK(NvBufSurfaceMemSet(surface, 0, 0, 42) == -1);
    CHECK(NvBufSurfaceMapEglImage(surface, 0) == -1);
    CHECK(NvBufSurfaceUnMapEglImage(surface, 0) == -1);
    CHECK(NvBufSurfaceDestroy(surface) == -1);
#ifdef HAVE_HIP
    if (device) {
        CHECK(plane.dataPtr == device);
        CHECK(hipMemcpy(pixels, device, sizeof pixels, hipMemcpyDeviceToHost) == hipSuccess);
        for (size_t i = 0; i < sizeof pixels; ++i)
            CHECK(pixels[i] == 0x5a);
        CHECK(hipFree(device) == hipSuccess);
        puts("AMD caller-owned device allocation retained and freed by caller");
    }
    else
#endif
        CHECK(plane.dataPtr == pixels && pixels[0] == 0);
    CHECK(munmap(region, (size_t)page * 2) == 0);
    puts("caller-owned public surface: safe rejection, storage retained");
    return 0;
}
