/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Conformance tests for libnvbufsurface (packet B1).
 * Derived from includes/nvbufsurface.h + docs/research/contracts/PORTING-MATRIX.md
 * BEFORE implementation. CPU CI covers SYSTEM + NS-v1 rows; VA/HIP rows skip
 * when NvBufSurfaceCreate(CUDA_DEVICE) fails (no GPU in the ubuntu container).
 */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nvbufsurface.h"

static int g_fail;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* ---- ABI layout / enum values (contract = the header) ---- */
_Static_assert(NVBUF_MAX_PLANES == 4, "max planes ABI");
_Static_assert(STRUCTURE_PADDING == 4, "padding ABI");
_Static_assert(offsetof(NvBufSurface, gpuId) == 0, "gpuId first");
_Static_assert(offsetof(NvBufSurfaceParams, width) == 0, "params.width first");
_Static_assert(NVBUF_MEM_DEFAULT == 0, "DEFAULT=0");
_Static_assert(NVBUF_MEM_CUDA_PINNED == 1, "PINNED=1");
_Static_assert(NVBUF_MEM_CUDA_DEVICE == 2, "DEVICE=2");
_Static_assert(NVBUF_MEM_CUDA_UNIFIED == 3, "UNIFIED=3");
_Static_assert(NVBUF_MEM_SURFACE_ARRAY == 4, "SURFACE_ARRAY=4");
_Static_assert(NVBUF_MEM_SYSTEM == 6, "SYSTEM=6");
_Static_assert(NVBUF_LAYOUT_PITCH == 0, "PITCH=0");
_Static_assert(NVBUF_COLOR_FORMAT_INVALID == 0, "INVALID=0");
_Static_assert(NVBUF_MAP_READ == 0 && NVBUF_MAP_WRITE == 1 && NVBUF_MAP_READ_WRITE == 2,
               "map flags");

static NvBufSurfaceCreateParams sys_nv12(uint32_t w, uint32_t h)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.gpuId = 0;
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    return p;
}

static void test_create_destroy_system(void)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p = sys_nv12(1920, 1080);
    CHECK(NvBufSurfaceCreate(&s, 2, &p) == 0, "create SYSTEM NV12 batch=2");
    CHECK(s != NULL, "surf non-NULL");
    CHECK(s->batchSize == 2, "batchSize");
    CHECK(s->numFilled == 2, "numFilled initialized to batch");
    CHECK(s->memType == NVBUF_MEM_SYSTEM, "memType SYSTEM");
    CHECK(s->gpuId == 0, "gpuId");
    CHECK(s->isImportedBuf == false, "not imported");
    CHECK(s->surfaceList != NULL, "surfaceList");
    CHECK(s->surfaceList[0].width == 1920 && s->surfaceList[0].height == 1080, "dims");
    CHECK(s->surfaceList[0].colorFormat == NVBUF_COLOR_FORMAT_NV12, "NV12");
    CHECK(s->surfaceList[0].layout == NVBUF_LAYOUT_PITCH, "pitch layout");
    CHECK(s->surfaceList[0].planeParams.num_planes == 2, "NV12 planes");
    CHECK(s->surfaceList[0].planeParams.width[0] == 1920, "Y width");
    CHECK(s->surfaceList[0].planeParams.height[0] == 1080, "Y height");
    CHECK(s->surfaceList[0].planeParams.width[1] == 960, "UV width");
    CHECK(s->surfaceList[0].planeParams.height[1] == 540, "UV height");
    CHECK(s->surfaceList[0].planeParams.pitch[0] >= 1920, "Y pitch >= width");
    CHECK(s->surfaceList[0].dataPtr != NULL, "SYSTEM dataPtr");
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == NULL, "unmapped at create");
    CHECK(NvBufSurfaceDestroy(s) == 0, "destroy");
}

static void test_create_rejects(void)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p = sys_nv12(64, 64);
    CHECK(NvBufSurfaceCreate(NULL, 1, &p) == -1, "NULL out");
    CHECK(NvBufSurfaceCreate(&s, 0, &p) == -1, "batch 0");
    CHECK(NvBufSurfaceCreate(&s, 1, NULL) == -1, "NULL params");
    CHECK(NvBufSurfaceDestroy(NULL) == -1, "destroy NULL");
    p.memType = NVBUF_MEM_SURFACE_ARRAY;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == -1, "SURFACE_ARRAY NS-v1");
    p.memType = NVBUF_MEM_HANDLE;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == -1, "HANDLE NS-v1");
    p.memType = NVBUF_MEM_CUDA_ARRAY;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == -1, "CUDA_ARRAY NS-v1");
}

static void test_map_memset_unmap(void)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p = sys_nv12(320, 240);
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0, "create");
    CHECK(NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ_WRITE) == 0, "map all planes");
    CHECK(s->surfaceList[0].mappedAddr.addr[0] != NULL, "Y mapped");
    CHECK(s->surfaceList[0].mappedAddr.addr[1] != NULL, "UV mapped");
    CHECK(NvBufSurfaceMemSet(s, 0, 0, 0x5A) == 0, "memset Y");
    unsigned char *y = (unsigned char *)s->surfaceList[0].mappedAddr.addr[0];
    CHECK(y[0] == 0x5A && y[s->surfaceList[0].planeParams.pitch[0] + 1] == 0x5A, "Y filled");
    CHECK(NvBufSurfaceUnMap(s, 0, -1) == 0, "unmap");
    CHECK(s->surfaceList[0].mappedAddr.addr[0] == NULL, "Y cleared");
    CHECK(NvBufSurfaceDestroy(s) == 0, "destroy");
}

static void test_copy_and_raw(void)
{
    NvBufSurface *a = NULL, *b = NULL;
    NvBufSurfaceCreateParams p = sys_nv12(64, 64);
    CHECK(NvBufSurfaceCreate(&a, 1, &p) == 0 && NvBufSurfaceCreate(&b, 1, &p) == 0, "pair");
    CHECK(NvBufSurfaceMap(a, -1, -1, NVBUF_MAP_READ_WRITE) == 0, "map a");
    CHECK(NvBufSurfaceMemSet(a, 0, 0, 0x11) == 0, "fill a Y");
    CHECK(NvBufSurfaceCopy(a, b) == 0, "copy");
    CHECK(NvBufSurfaceMap(b, 0, 0, NVBUF_MAP_READ) == 0, "map b Y");
    CHECK(((unsigned char *)b->surfaceList[0].mappedAddr.addr[0])[0] == 0x11, "copied");
    unsigned char raw[64 * 64];
    memset(raw, 0, sizeof(raw));
    CHECK(NvBufSurface2Raw(a, 0, 0, 64, 64, raw) == 0, "2Raw");
    CHECK(raw[0] == 0x11, "raw extracted");
    memset(raw, 0x22, 64);
    CHECK(Raw2NvBufSurface(raw, 0, 0, 64, 64, b) == 0, "Raw2");
    CHECK(((unsigned char *)b->surfaceList[0].mappedAddr.addr[0])[0] == 0x22, "raw imported");
    NvBufSurfaceDestroy(a);
    NvBufSurfaceDestroy(b);
}

static void test_allocate_and_mapparams(void)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceAllocateParams ap;
    memset(&ap, 0, sizeof(ap));
    ap.params = sys_nv12(128, 128);
    ap.memtag = NvBufSurfaceTag_VIDEO_CONVERT;
    CHECK(NvBufSurfaceAllocate(&s, 1, &ap) == 0, "Allocate");
    NvBufSurfaceMapParams mp;
    memset(&mp, 0, sizeof(mp));
    CHECK(NvBufSurfaceGetMapParams(s, 0, &mp) == 0, "GetMapParams");
    CHECK(mp.num_planes == 2, "planes");
    CHECK(mp.colorFormat == NVBUF_COLOR_FORMAT_NV12, "fmt");
    CHECK(mp.memType == NVBUF_MEM_SYSTEM, "mem");
    CHECK(mp.planes[0].width == 128 && mp.planes[0].height == 128, "Y plane");
    CHECK(NvBufSurfaceDestroy(s) == 0, "destroy");
}

static void test_size_only(void)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.size = 4096;
    p.memType = NVBUF_MEM_SYSTEM;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0, "size-only");
    CHECK(s->surfaceList[0].dataSize >= 4096, "dataSize");
    CHECK(s->surfaceList[0].dataPtr != NULL, "blob");
    CHECK(NvBufSurfaceDestroy(s) == 0, "destroy");
}

static void test_ns_v1_and_deviceinfo(void)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p = sys_nv12(32, 32);
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0, "create");
    CHECK(NvBufSurfaceMapEglImage(s, 0) == -1, "EGL NS-v1");
    CHECK(NvBufSurfaceUnMapEglImage(s, 0) == -1, "EGL unmap NS-v1");
    CHECK(NvBufSurfaceMapNvmmBuffer(s, 0) == -1, "NVMM NS-v1");
    CHECK(NvBufSurfaceUnMapNvmmBuffer(s, 0) == -1, "NVMM unmap NS-v1");
    NvBufSurfaceGPUL2SyncParams lp;
    memset(&lp, 0, sizeof(lp));
    lp.type = NVBUF_GPU_L2_CACHE_FLUSH_INVALIDATE;
    CHECK(NvBufSurfaceSyncGpuL2CacheForDevice(s, 0, &lp) == 0, "L2 no-op OK");
    NvBufSurfaceDeviceInfo info;
    memset(&info, 0, sizeof(info));
    CHECK(NvBufSurfaceGetDeviceInfo(&info) == 0, "GetDeviceInfo");
    CHECK(info.driverType == NVBUF_DRIVER_TYPE_UNKNOWN, "not nvgpu/RM");
    CHECK(info.isVicPresent == false, "no VIC");
    CHECK(info.platformType == NVBUF_PLATFORM_TYPE_UNKNOWN, "not Jetson");
    CHECK(NvBufSurfaceSyncForCpu(s, 0, -1) == 0, "sync cpu SYSTEM is OK");
    CHECK(NvBufSurfaceSyncForDevice(s, 0, -1) == 0, "sync device SYSTEM is OK");
    NvBufSurfaceDestroy(s);
}

static void test_rgba_and_gray(void)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = 16;
    p.height = 16;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0, "RGBA");
    CHECK(s->surfaceList[0].planeParams.num_planes == 1, "1 plane");
    CHECK(s->surfaceList[0].planeParams.bytesPerPix[0] == 4, "4 bpp");
    NvBufSurfaceDestroy(s);
    p.colorFormat = NVBUF_COLOR_FORMAT_GRAY8;
    CHECK(NvBufSurfaceCreate(&s, 1, &p) == 0, "GRAY8");
    CHECK(s->surfaceList[0].planeParams.num_planes == 1, "1 plane");
    CHECK(s->surfaceList[0].planeParams.bytesPerPix[0] == 1, "1 bpp");
    NvBufSurfaceDestroy(s);
}

static void test_device_path_or_skip(void)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = 320;
    p.height = 240;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_DEFAULT;
    int rc = NvBufSurfaceCreate(&s, 1, &p);
    if (rc != 0) {
        printf("SKIP device path (no VA/HIP on this runner)\n");
        return;
    }
    CHECK(s->memType == NVBUF_MEM_CUDA_DEVICE || s->memType == NVBUF_MEM_DEFAULT, "dGPU default");
    CHECK(s->surfaceList[0].layout == NVBUF_LAYOUT_PITCH, "PL (linear policy)");
    CHECK(NvBufSurfaceMap(s, 0, -1, NVBUF_MAP_READ_WRITE) == 0, "cpu map device surf");
    CHECK(s->surfaceList[0].mappedAddr.addr[0] != NULL, "Y mmap");
    CHECK(NvBufSurfaceMemSet(s, 0, 0, 0x7E) == 0, "memset device");
    CHECK(((unsigned char *)s->surfaceList[0].mappedAddr.addr[0])[0] == 0x7E, "saw fill");
    CHECK(NvBufSurfaceMapCudaBuffer(s, 0) == 0, "HIP acquire");
    CHECK(s->surfaceList[0].mappedAddr.cudaPtr != NULL, "cudaPtr");
    CHECK(NvBufSurfaceUnMapCudaBuffer(s, 0) == 0, "HIP release");
    CHECK(NvBufSurfaceUnMap(s, 0, -1) == 0, "unmap");
    CHECK(NvBufSurfaceDestroy(s) == 0, "destroy device");
}

int main(void)
{
    test_create_destroy_system();
    test_create_rejects();
    test_map_memset_unmap();
    test_copy_and_raw();
    test_allocate_and_mapparams();
    test_size_only();
    test_ns_v1_and_deviceinfo();
    test_rgba_and_gray();
    test_device_path_or_skip();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvbufsurface: all checks passed\n");
    return 0;
}
