/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Contract: PORTING-MATRIX MapCudaBuffer acquire/release and frozen public API. */
#include "nvbufsurface.h"
#include "nvbufsurface_priv.h"

#include <hip/hip_runtime_api.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr)                                                                                \
    do {                                                                                           \
        if (!(expr)) {                                                                             \
            fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr);                             \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

static int current_device_is(int id)
{
    int current = -1;
    return hipGetDevice(&current) == hipSuccess && current == id;
}

int main(int argc, char **argv)
{
    CHECK(argc == 4);
    int target = atoi(argv[1]);
    int caller = atoi(argv[2]);
    const char *mode = argv[3];
    CHECK(strcmp(mode, "va") == 0 || strcmp(mode, "linear") == 0 || strcmp(mode, "pinned") == 0 ||
          strcmp(mode, "unified") == 0 || strcmp(mode, "system") == 0);
    int count = 0;
    CHECK(hipGetDeviceCount(&count) == hipSuccess);
    CHECK(target >= 0 && target < count && caller >= 0 && caller < count);
    CHECK(target != caller);

    NvBufSurfaceCreateParams params = {0};
    params.gpuId = (uint32_t)target;
    params.memType = strcmp(mode, "system") == 0    ? NVBUF_MEM_SYSTEM
                     : strcmp(mode, "pinned") == 0  ? NVBUF_MEM_CUDA_PINNED
                     : strcmp(mode, "unified") == 0 ? NVBUF_MEM_CUDA_UNIFIED
                                                    : NVBUF_MEM_CUDA_DEVICE;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.width = 128;
    params.height = 64;
    if (strcmp(mode, "va") != 0) {
        params.size = 4096;
        params.isContiguous = strcmp(mode, "pinned") == 0;
    }
    NvBufSurface *surface = NULL;
    CHECK(NvBufSurfaceCreate(&surface, 3, &params) == 0);
    CHECK(surface != NULL);
    NvBufBatch *batch = nvbuf_batch_from_pub(surface);
#ifdef MAINSTREAM_HAVE_VA
    if (strcmp(mode, "va") == 0) {
        CHECK(batch->items[0].va && batch->items[1].va && batch->items[2].va);
    }
    else {
        CHECK(batch->items[0].sys && batch->items[1].sys && batch->items[2].sys);
    }
#else
    CHECK(strcmp(mode, "va") != 0);
    CHECK(batch->items[0].sys && batch->items[1].sys && batch->items[2].sys);
#endif

    CHECK(NvBufSurfaceMapCudaBuffer(NULL, 0) == -1);
    CHECK(NvBufSurfaceMapCudaBuffer(surface, -2) == -1);
    CHECK(NvBufSurfaceMapCudaBuffer(surface, 3) == -1);
    CHECK(NvBufSurfaceUnMapCudaBuffer(surface, -2) == -1);
    CHECK(NvBufSurfaceUnMapCudaBuffer(surface, 3) == -1);
    if (strcmp(mode, "system") == 0) {
        CHECK(NvBufSurfaceMapCudaBuffer(surface, -1) == -1);
        CHECK(surface->surfaceList[0].mappedAddr.cudaPtr == NULL);
        CHECK(NvBufSurfaceDestroy(surface) == 0);
        return 0;
    }

    CHECK(hipSetDevice(caller) == hipSuccess);
    CHECK(NvBufSurfaceMapCudaBuffer(surface, 0) == 0);
    CHECK(current_device_is(caller));
    void *prior = surface->surfaceList[0].mappedAddr.cudaPtr;
    CHECK(prior != NULL);
    hipPointerAttribute_t attributes;
    CHECK(hipPointerGetAttributes(&attributes, prior) == hipSuccess);

    /* A failed batch acquire must retain an earlier caller-owned mapping and
     * remove only mappings it created before the failure. */
    void *saved_sys = batch->items[2].sys;
#ifdef MAINSTREAM_HAVE_VA
    NvVaSurface *saved_va = batch->items[2].va;
    batch->items[2].va = NULL;
#endif
    batch->items[2].sys = NULL;
    CHECK(NvBufSurfaceMapCudaBuffer(surface, -1) == -1);
    CHECK(current_device_is(caller));
    CHECK(surface->surfaceList[0].mappedAddr.cudaPtr == prior);
    CHECK(surface->surfaceList[1].mappedAddr.cudaPtr == NULL);
#ifdef MAINSTREAM_HAVE_VA
    batch->items[2].va = saved_va;
#endif
    batch->items[2].sys = saved_sys;

    CHECK(NvBufSurfaceMapCudaBuffer(surface, -1) == 0);
    CHECK(current_device_is(caller));
    void *mapped[3];
    void *owned[3];
    for (int i = 0; i < 3; i++) {
        void *ptr = surface->surfaceList[i].mappedAddr.cudaPtr;
        CHECK(ptr != NULL);
        mapped[i] = ptr;
        owned[i] = surface->surfaceList[i].dataPtr;
        CHECK(hipPointerGetAttributes(&attributes, ptr) == hipSuccess);
        CHECK(hipSetDevice(target) == hipSuccess);
        CHECK(hipPointerGetAttributes(&attributes, ptr) == hipSuccess);
        hipError_t write_result = hipMemset(ptr, 0x40 + i, 1);
        if (write_result != hipSuccess)
            fprintf(stderr, "gpu=%d item=%d hipMemset: %s\n", target, i,
                    hipGetErrorString(write_result));
        CHECK(write_result == hipSuccess);
        unsigned char value = 0;
        CHECK(hipMemcpy(&value, ptr, 1, hipMemcpyDeviceToHost) == hipSuccess);
        CHECK(value == (unsigned char)(0x40 + i));
        CHECK(hipSetDevice(caller) == hipSuccess);
    }
    CHECK(NvBufSurfaceUnMapCudaBuffer(surface, -1) == 0);
    CHECK(current_device_is(caller));
    CHECK(surface->surfaceList[0].mappedAddr.cudaPtr == mapped[0]);
    CHECK(NvBufSurfaceUnMapCudaBuffer(surface, 0) == 0);
    for (int i = 0; i < 3; i++) {
        CHECK(surface->surfaceList[i].mappedAddr.cudaPtr == NULL);
        CHECK(surface->surfaceList[i].dataPtr == owned[i]);
    }
    CHECK(NvBufSurfaceMapCudaBuffer(surface, -1) == 0);
    CHECK(current_device_is(caller));
    for (int i = 0; i < 3; i++)
        CHECK(surface->surfaceList[i].mappedAddr.cudaPtr == mapped[i]);
    surface->batchSize = 0;
    CHECK(NvBufSurfaceMapCudaBuffer(surface, 0) == 0);
    CHECK(NvBufSurfaceUnMapCudaBuffer(surface, 0) == 0);
    surface->batchSize = 3;
    CHECK(NvBufSurfaceDestroy(surface) == 0);
    CHECK(current_device_is(caller));
    return 0;
}
