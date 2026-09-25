/* SPDX-License-Identifier: Apache-2.0 */
/* Contract: frozen nvbufsurface.h, Create/Allocate and plane parameters. */
#include "nvbufsurface.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#ifdef __linux__
#include <dirent.h>
static int fd_count(void)
{
    DIR *d = opendir("/proc/self/fd");
    if (!d)
        return -1;
    int n = 0;
    while (readdir(d))
        n++;
    closedir(d);
    return n;
}
#endif
#ifdef HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif
static int failures;
#define CHECK(x)                                                                                   \
    do {                                                                                           \
        if (!(x)) {                                                                                \
            fprintf(stderr, "%d: %s\n", __LINE__, #x);                                             \
            failures++;                                                                            \
        }                                                                                          \
    } while (0)
static void host_contract(void)
{
    NvBufSurfaceAllocateParams a = {0};
    a.params.memType = NVBUF_MEM_SYSTEM;
    a.params.layout = NVBUF_LAYOUT_PITCH;
    a.params.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    a.params.width = 17;
    a.params.height = 5;
    a.disablePitchPadding = true;
    a.displayscanformat = NVBUF_DISPLAYSCANFORMAT_INTERLACED;
    NvBufSurface *s = NULL;
    CHECK(NvBufSurfaceAllocate(&s, 2, &a) == 0);
    if (s) {
        CHECK(s->surfaceList[0].pitch == 68);
        CHECK(s->surfaceList[1].dataSize == 340);
        CHECK(s->surfaceList[0].paramex != NULL);
        if (s->surfaceList[0].paramex) {
            CHECK(s->surfaceList[0].paramex->planeParamsex.scanformat[0] ==
                  NVBUF_DISPLAYSCANFORMAT_INTERLACED);
            CHECK(s->surfaceList[0].paramex->planeParamsex.secondfieldoffset[0] == 68);
        }
        CHECK(NvBufSurfaceDestroy(s) == 0);
    }
    a.params.colorFormat = NVBUF_COLOR_FORMAT_GRAY8;
    s = NULL;
    CHECK(NvBufSurfaceAllocate(&s, 1, &a) == 0);
    if (s) {
        CHECK(s->surfaceList[0].pitch == 18);
        NvBufSurfaceDestroy(s);
    }
    a.params.size = 127;
    a.params.layout = NVBUF_LAYOUT_BLOCK_LINEAR;
    a.params.colorFormat = NVBUF_COLOR_FORMAT_INVALID;
    NvBufSurfaceCreateParams before = a.params;
    s = NULL;
    CHECK(NvBufSurfaceCreate(&s, 2, &a.params) == 0);
    CHECK(memcmp(&before, &a.params, sizeof(before)) == 0);
    if (s) {
        CHECK(s->surfaceList[1].dataSize == 127);
        NvBufSurfaceDestroy(s);
    }
    a.params.size = 0;
    a.params.layout = NVBUF_LAYOUT_PITCH;
    a.params.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    a.params.width = UINT32_MAX / 4 + 1;
    a.params.height = 1;
    s = NULL;
    CHECK(NvBufSurfaceCreate(&s, 1, &a.params) == -1);
    if (s)
        NvBufSurfaceDestroy(s);
    a.params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    a.params.width = 17;
    a.params.height = 5;
    s = NULL;
    CHECK(NvBufSurfaceAllocate(&s, 1, &a) == 0);
    if (s) {
        CHECK(s->surfaceList[0].planeParams.width[1] == 9);
        CHECK(s->surfaceList[0].planeParams.height[1] == 3);
        NvBufSurfaceDestroy(s);
    }
    a.params.width = 0;
    s = NULL;
    CHECK(NvBufSurfaceCreate(&s, 1, &a.params) == -1);
    if (s)
        NvBufSurfaceDestroy(s);
}
static void device_contract(unsigned gpu)
{
#ifdef HAVE_HIP
    int devices = 0, previous = 0;
    CHECK(hipGetDeviceCount(&devices) == hipSuccess);
    CHECK(devices > (int)gpu);
    hipDeviceProp_t properties;
    CHECK(hipGetDeviceProperties(&properties, (int)gpu) == hipSuccess);
    fprintf(stderr, "device %u: %s\n", gpu, properties.name);
    CHECK(hipSetDevice(devices > 1 ? ((int)gpu + 1) % devices : (int)gpu) == hipSuccess);
    CHECK(hipGetDevice(&previous) == hipSuccess);
    for (int type = NVBUF_MEM_CUDA_PINNED; type <= NVBUF_MEM_CUDA_UNIFIED; type += 2) {
        NvBufSurfaceCreateParams raw = {0};
        raw.gpuId = gpu;
        raw.memType = (NvBufSurfaceMemType)type;
        raw.size = 4096;
        NvBufSurface *batch = NULL;
        CHECK(NvBufSurfaceCreate(&batch, 2, &raw) == 0);
        int current = -1;
        CHECK(hipGetDevice(&current) == hipSuccess && current == previous);
        if (!batch)
            continue;
        for (unsigned i = 0; i < 2; i++) {
            hipPointerAttribute_t attr = {0};
            CHECK(hipPointerGetAttributes(&attr, batch->surfaceList[i].dataPtr) == hipSuccess);
            if (type == NVBUF_MEM_CUDA_PINNED)
                CHECK(attr.type == hipMemoryTypeHost);
            else
                CHECK(attr.isManaged);
        }
        CHECK(NvBufSurfaceDestroy(batch) == 0);
    }
#endif
    /* Header contracts apply to CUDA memory as well as SYSTEM: raw size,
     * contiguous batch storage and exact unpadded row pitches. */
    for (int type = NVBUF_MEM_CUDA_PINNED; type <= NVBUF_MEM_CUDA_UNIFIED; type++) {
        for (unsigned mode = 0; mode < 3; mode++) {
            NvBufSurfaceAllocateParams a = {0};
            a.params.gpuId = gpu;
            a.params.memType = (NvBufSurfaceMemType)type;
            a.params.width = 17;
            a.params.height = 5;
            a.params.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
            a.params.isContiguous = mode != 0;
            a.disablePitchPadding = true;
            if (mode == 2) {
                a.params.size = 127;
                a.params.width = a.params.height = 0;
                a.params.colorFormat = NVBUF_COLOR_FORMAT_INVALID;
                a.params.layout = NVBUF_LAYOUT_BLOCK_LINEAR;
            }
            NvBufSurface *s = NULL;
            CHECK(NvBufSurfaceAllocate(&s, 3, &a) == 0);
            if (!s)
                continue;
            for (unsigned i = 0; i < 3; i++) {
                CHECK(s->surfaceList[i].pitch == (mode == 2 ? 127u : 68u));
                CHECK(s->surfaceList[i].dataSize == (mode == 2 ? 127u : 340u));
                CHECK(s->surfaceList[i].dataPtr != NULL);
                CHECK(NvBufSurfaceMapCudaBuffer(s, i) == 0);
                CHECK(s->surfaceList[i].mappedAddr.cudaPtr != NULL);
                CHECK(NvBufSurfaceUnMapCudaBuffer(s, i) == 0);
                if (mode && i)
                    CHECK((uintptr_t)s->surfaceList[i].dataPtr ==
                          (uintptr_t)s->surfaceList[0].dataPtr + i * s->surfaceList[0].dataSize);
#ifdef HAVE_HIP
                unsigned char got = 0;
                CHECK(hipMemset(s->surfaceList[i].dataPtr, 0x30 + i, s->surfaceList[i].dataSize) ==
                      hipSuccess);
                CHECK(hipMemcpy(&got, s->surfaceList[i].dataPtr, 1, hipMemcpyDefault) ==
                      hipSuccess);
                CHECK(got == 0x30 + i);
#endif
            }
#ifdef HAVE_HIP
            if (devices > 1)
                CHECK(hipSetDevice(((int)gpu + 1) % devices) == hipSuccess);
#endif
            CHECK(NvBufSurfaceDestroy(s) == 0);
        }
    }
    const struct {
        NvBufSurfaceColorFormat format;
        unsigned planes, bpp0, bpp1;
        int dmabuf;
    } formats[] = {
        {NVBUF_COLOR_FORMAT_NV12, 2, 1, 2, 1},      {NVBUF_COLOR_FORMAT_RGBA, 1, 4, 0, 1},
        {NVBUF_COLOR_FORMAT_NV12_10LE, 2, 2, 4, 1}, {NVBUF_COLOR_FORMAT_YUV420, 3, 1, 1, 1},
        {NVBUF_COLOR_FORMAT_BGRA, 1, 4, 0, 1},      {NVBUF_COLOR_FORMAT_BGRx, 1, 4, 0, 1},
        {NVBUF_COLOR_FORMAT_GRAY8, 1, 1, 0, 1},     {NVBUF_COLOR_FORMAT_RGB, 1, 3, 0, 0},
        {NVBUF_COLOR_FORMAT_BGR, 1, 3, 0, 0},       {NVBUF_COLOR_FORMAT_ARGB, 1, 4, 0, 0},
        {NVBUF_COLOR_FORMAT_ABGR, 1, 4, 0, 0},      {NVBUF_COLOR_FORMAT_RGBx, 1, 4, 0, 0},
    };
    for (unsigned f = 0; f < sizeof(formats) / sizeof(formats[0]); ++f) {
        NvBufSurfaceAllocateParams a = {0};
        a.params.gpuId = gpu;
        a.params.memType = NVBUF_MEM_CUDA_DEVICE;
        a.params.layout = NVBUF_LAYOUT_PITCH;
        a.params.width = 128;
        a.params.height = 64;
        a.params.colorFormat = formats[f].format;
        NvBufSurface *s = NULL;
        int rc = NvBufSurfaceAllocate(&s, 2, &a);
        fprintf(stderr, "gpu=%u format=%d allocate=%d\n", gpu, formats[f].format, rc);
        CHECK(rc == 0);
        if (!s)
            continue;
        for (unsigned i = 0; i < 2; ++i) {
            NvBufSurfaceParams *p = &s->surfaceList[i];
            NvBufSurfacePlaneParams *pp = &p->planeParams;
            CHECK(p->dataPtr != NULL);
            CHECK(pp->num_planes == formats[f].planes);
            CHECK(pp->bytesPerPix[0] == formats[f].bpp0);
            if (pp->num_planes > 1)
                CHECK(pp->bytesPerPix[1] == formats[f].bpp1);
            for (unsigned j = 0; j < pp->num_planes; ++j)
                CHECK(pp->psize[j] == pp->pitch[j] * pp->height[j]);
#ifdef HAVE_SURFACE_VA
            if (formats[f].dmabuf) {
                CHECK(p->bufferDesc > 0);
                CHECK(NvBufSurfaceMap(s, i, -1, NVBUF_MAP_READ_WRITE) == 0);
            }
            else
                CHECK(p->bufferDesc == 0);
#endif
            CHECK(NvBufSurfaceMapCudaBuffer(s, i) == 0);
            CHECK(p->mappedAddr.cudaPtr != NULL);
            void *allocated = p->dataPtr;
            CHECK(NvBufSurfaceUnMapCudaBuffer(s, i) == 0);
            CHECK(p->dataPtr == allocated);
            CHECK(NvBufSurfaceMapCudaBuffer(s, i) == 0);
            CHECK(p->mappedAddr.cudaPtr == allocated);
#ifdef HAVE_HIP
            if (p->mappedAddr.cudaPtr) {
                unsigned char actual = 0;
                CHECK(hipSetDevice((int)gpu) == hipSuccess);
                CHECK(hipMemset(p->mappedAddr.cudaPtr, 0x5a, pp->psize[0]) == hipSuccess);
                CHECK(hipMemcpy(&actual, p->mappedAddr.cudaPtr, 1, hipMemcpyDeviceToHost) ==
                      hipSuccess);
                CHECK(actual == 0x5a);
                for (unsigned plane = 1; plane < pp->num_planes; plane++) {
                    void *address = (unsigned char *)p->dataPtr + pp->offset[plane];
                    CHECK(hipMemset(address, 0x40 + plane, pp->psize[plane]) == hipSuccess);
                    CHECK(hipMemcpy(&actual, address, 1, hipMemcpyDeviceToHost) == hipSuccess);
                    CHECK(actual == 0x40 + plane);
                }
            }
#endif
        }
        CHECK(NvBufSurfaceDestroy(s) == 0);
    }
}

int main(int argc, char **argv)
{
    if (argc == 2) {
        unsigned gpu = (unsigned)strtoul(argv[1], NULL, 10);
        device_contract(gpu);
#ifdef __linux__
        int before = fd_count();
#endif
        device_contract(gpu);
#ifdef __linux__
        int after = fd_count();
        fprintf(stderr, "descriptor count before=%d after=%d\n", before, after);
        CHECK(before >= 0 && after == before);
#endif
    }
    else
        host_contract();
    return failures ? 1 : 0;
}
