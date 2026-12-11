/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Conformance tests for libnvbufsurface (MapEglImage and NVMM alias).
 * Derived from includes/nvbufsurface.h (not from the implementation).
 * CPU CI covers SYSTEM + NS-v1 rows; VA/HIP/EGL rows skip when
 * NvBufSurfaceCreate(CUDA_DEVICE) fails or GBM/EGL dma-buf is unavailable.
 */
#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nvbufsurface.h"

#if defined(HAVE_EGL) && defined(HAVE_GBM)
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <gbm.h>
#endif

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
    /* nvbufsurface.h: numFilled is "Initialized to zero when an instance of
     * the structure is created"; the producer sets it once it fills slots. */
    CHECK(s->numFilled == 0, "numFilled initialized to zero");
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
    CHECK(NvBufSurfaceMapEglImage(s, 0) == -1, "SYSTEM MapEglImage unsupported");
    CHECK(NvBufSurfaceUnMapEglImage(s, 0) == -1, "SYSTEM UnMapEglImage unsupported");
    CHECK(s->surfaceList[0].mappedAddr.eglImage == NULL, "SYSTEM eglImage stays NULL");
    CHECK(NvBufSurfaceMapEglImage(NULL, 0) == -1, "MapEglImage NULL surf");
    CHECK(NvBufSurfaceUnMapEglImage(NULL, 0) == -1, "UnMapEglImage NULL surf");
    CHECK(NvBufSurfaceMapEglImage(s, 9) == -1, "MapEglImage bad index");
    CHECK(NvBufSurfaceMapNvmmBuffer(s, 0) == -1, "NVMM NS-v1");
    CHECK(NvBufSurfaceUnMapNvmmBuffer(s, 0) == NvBufSurfaceUnMapCudaBuffer(s, 0),
          "NVMM unmap aliases CUDA unmap");
    CHECK(NvBufSurfaceMapNvmmBuffer(NULL, 0) == -1, "NVMM map rejects NULL surf");
    CHECK(NvBufSurfaceUnMapNvmmBuffer(NULL, 0) == -1, "NVMM unmap rejects NULL surf");
    CHECK(NvBufSurfaceMapNvmmBuffer(s, 9) == -1, "NVMM map rejects bad index");
    CHECK(NvBufSurfaceUnMapNvmmBuffer(s, 9) == -1, "NVMM unmap rejects bad index");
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

/* Header contract: -1 selects all buffers/planes; any other index must name
 * an existing buffer and plane. Invalid requests must report failure. */
static void test_sync_argument_contract(void)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p = sys_nv12(32, 32);
    CHECK(NvBufSurfaceCreate(&s, 2, &p) == 0, "sync batch create");
    if (!s)
        return;
    CHECK(NvBufSurfaceSyncForCpu(s, -1, -1) == 0, "CPU sync all");
    CHECK(NvBufSurfaceSyncForDevice(s, -1, -1) == 0, "device sync all");
    CHECK(NvBufSurfaceSyncForCpu(s, 1, 1) == 0, "CPU sync selected UV");
    CHECK(NvBufSurfaceSyncForDevice(s, 1, 1) == 0, "device sync selected UV");
    CHECK(NvBufSurfaceSyncForCpu(NULL, 0, 0) == -1, "CPU sync null");
    CHECK(NvBufSurfaceSyncForDevice(NULL, 0, 0) == -1, "device sync null");
    CHECK(NvBufSurfaceSyncForCpu(s, -2, 0) == -1, "CPU sync negative index");
    CHECK(NvBufSurfaceSyncForDevice(s, 2, 0) == -1, "device sync past batch");
    CHECK(NvBufSurfaceSyncForCpu(s, 0, -2) == -1, "CPU sync negative plane");
    CHECK(NvBufSurfaceSyncForDevice(s, 0, 2) == -1, "device sync past planes");
    CHECK(NvBufSurfaceSyncForCpu(s, -1, 2) == -1, "CPU sync invalid plane across batch");
    CHECK(NvBufSurfaceSyncForDevice(s, -1, -2) == -1, "device sync invalid plane across batch");
    CHECK(NvBufSurfaceDestroy(s) == 0, "sync batch destroy");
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
    CHECK(s->surfaceList[0].mappedAddr.cudaPtr == NULL, "cudaPtr cleared by CUDA release");
    CHECK(NvBufSurfaceMapNvmmBuffer(s, 0) == 0, "NVMM alias HIP acquire");
    CHECK(s->surfaceList[0].mappedAddr.cudaPtr != NULL, "NVMM alias exposes HIP pointer");
    CHECK(NvBufSurfaceUnMapNvmmBuffer(s, 0) == 0, "NVMM alias HIP release");
    CHECK(s->surfaceList[0].mappedAddr.cudaPtr == NULL, "cudaPtr cleared by NVMM release");
    CHECK(NvBufSurfaceUnMap(s, 0, -1) == 0, "unmap");
    CHECK(NvBufSurfaceDestroy(s) == 0, "destroy device");
}

static int have_drm_render(void)
{
    static const char *nodes[] = {"/dev/dri/renderD128", "/dev/dri/renderD129",
                                  "/dev/dri/renderD130"};
    for (unsigned i = 0; i < sizeof(nodes) / sizeof(nodes[0]); i++) {
        if (access(nodes[i], R_OK | W_OK) == 0)
            return 1;
    }
    return 0;
}

/* Independent GBM+EGL init (no window). Contract: SKIP without DRM/EGL. */
static int egl_gbm_probe(void)
{
#if defined(HAVE_EGL) && defined(HAVE_GBM)
    static const char *nodes[] = {"/dev/dri/renderD128", "/dev/dri/renderD129"};
    for (unsigned i = 0; i < sizeof(nodes) / sizeof(nodes[0]); i++) {
        int fd = open(nodes[i], O_RDWR | O_CLOEXEC);
        if (fd < 0)
            continue;
        struct gbm_device *gbm = gbm_create_device(fd);
        if (!gbm) {
            close(fd);
            continue;
        }
        PFNEGLGETPLATFORMDISPLAYEXTPROC get =
            (PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
        EGLDisplay dpy = EGL_NO_DISPLAY;
        if (get)
            dpy = get(EGL_PLATFORM_GBM_KHR, gbm, NULL);
        else
            dpy = eglGetPlatformDisplay(EGL_PLATFORM_GBM_KHR, gbm, NULL);
        EGLint maj = 0, min = 0;
        int ok = (dpy != EGL_NO_DISPLAY && eglInitialize(dpy, &maj, &min));
        if (ok) {
            const char *ext = eglQueryString(dpy, EGL_EXTENSIONS);
            ok = ext && strstr(ext, "EGL_EXT_image_dma_buf_import") != NULL;
            eglTerminate(dpy);
        }
        gbm_device_destroy(gbm);
        close(fd);
        if (ok)
            return 1;
    }
    return 0;
#else
    return 0;
#endif
}

static NvBufSurface *make_device_surf(NvBufSurfaceColorFormat fmt, uint32_t w, uint32_t h,
                                      uint32_t batch, uint32_t gpu_id)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = fmt;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    p.gpuId = gpu_id;
    if (NvBufSurfaceCreate(&s, batch, &p) != 0)
        return NULL;
    return s;
}

/*
 * Public-header contract: GetMapParams exports a DMA buffer descriptor for
 * Import in another owner; Import creates a separate surface, and FromFd
 * resolves the imported surface's owned descriptor. Exercise both a packed
 * format and the two-plane decoder format required by the porting matrix.
 */
static void test_device_dmabuf_import(void)
{
#ifndef HAVE_SURFACE_VA
    if (getenv("MAINSTREAM_REQUIRE_AMD"))
        CHECK(false, "AMD DMA buffer import gate requires the VA backend");
    else
        printf("SKIP device DMA buffer import (VA backend disabled)\n");
    return;
#endif
    const NvBufSurfaceColorFormat formats[] = {NVBUF_COLOR_FORMAT_RGBA, NVBUF_COLOR_FORMAT_NV12};
    const int require_amd = getenv("MAINSTREAM_REQUIRE_AMD") != NULL;
    const char *device = getenv("MAINSTREAM_GPU_ID");
    const uint32_t gpu_id = device ? (uint32_t)strtoul(device, NULL, 10) : 0;
    for (size_t f = 0; f < sizeof(formats) / sizeof(formats[0]); f++) {
        NvBufSurface *source = make_device_surf(formats[f], 64, 64, 1, gpu_id);
        NvBufSurface *imported = NULL;
        NvBufSurface *found = NULL;
        NvBufSurfaceMapParams exported;
        NvBufSurfaceMapParams roundtrip;
        if (!source) {
            if (require_amd)
                CHECK(0, "AMD device surface required for DMA buffer import gate");
            else
                printf("SKIP device DMA buffer import (VA/HIP surface unavailable)\n");
            return;
        }
        CHECK(NvBufSurfaceGetMapParams(source, 0, &exported) == 0,
              "export device DMA buffer parameters");
        CHECK(exported.memType == NVBUF_MEM_CUDA_DEVICE && exported.fd > 0,
              "device export has memory type and descriptor");
        {
            struct stat backing;
            int stat_rc = fstat((int)exported.fd, &backing);
            CHECK(stat_rc == 0, "exported DMA buffer descriptor is live");
            if (stat_rc == 0) {
                CHECK(exported.totalSize <= (uint64_t)backing.st_size,
                      "exported total size fits DMA buffer");
                for (uint32_t p = 0; p < exported.num_planes; p++)
                    CHECK((uint64_t)exported.planes[p].offset + exported.planes[p].psize <=
                              (uint64_t)backing.st_size,
                          "exported plane fits DMA buffer");
            }
        }
        {
            int alias = dup((int)exported.fd);
            CHECK(alias >= 0, "duplicate exported device descriptor");
            if (alias >= 0) {
                CHECK(NvBufSurfaceFromFd(alias, (void **)&found) == 0 && found == source,
                      "FromFd accepts an alias of the same DMA buffer");
                close(alias);
            }
            found = NULL;
        }
        exported.scanformat = NVBUF_DISPLAYSCANFORMAT_INTERLACED;
        exported.chromaSubsampling.chromaLocHoriz = 1;
        exported.chromaSubsampling.chromaLocVert = 2;
        exported.planes[0].secondfieldoffset = 128;
        exported.planes[0].flags = 0x12;
        CHECK(NvBufSurfaceImport(&imported, &exported) == 0,
              "import device DMA buffer through public API");
        CHECK(imported != NULL && imported != source && imported->isImportedBuf,
              "device import has independent ownership");
        if (imported) {
            CHECK(imported->memType == NVBUF_MEM_CUDA_DEVICE,
                  "device import preserves memory type");
            CHECK(imported->surfaceList[0].dataPtr != NULL,
                  "device import publishes allocated device pointer");
            CHECK(NvBufSurfaceGetMapParams(imported, 0, &roundtrip) == 0,
                  "export imported device parameters");
            CHECK(roundtrip.fd > 0 && roundtrip.fd != exported.fd,
                  "device import owns a distinct descriptor");
            CHECK(roundtrip.num_planes == exported.num_planes,
                  "device import preserves plane count");
            CHECK(roundtrip.scanformat == exported.scanformat &&
                      roundtrip.chromaSubsampling.chromaLocHoriz ==
                          exported.chromaSubsampling.chromaLocHoriz &&
                      roundtrip.chromaSubsampling.chromaLocVert ==
                          exported.chromaSubsampling.chromaLocVert &&
                      roundtrip.planes[0].secondfieldoffset ==
                          exported.planes[0].secondfieldoffset &&
                      roundtrip.planes[0].flags == exported.planes[0].flags,
                  "device import preserves extended map metadata");
            CHECK(NvBufSurfaceFromFd((int)roundtrip.fd, (void **)&found) == 0 && found == imported,
                  "FromFd resolves imported device descriptor");
            CHECK(NvBufSurfaceMapCudaBuffer(imported, 0) == 0, "HIP maps imported DMA buffer");
            CHECK(imported->surfaceList[0].mappedAddr.cudaPtr != NULL,
                  "HIP import exposes device pointer");
            CHECK(imported->surfaceList[0].mappedAddr.cudaPtr == imported->surfaceList[0].dataPtr,
                  "device pointer agrees with HIP map");
            CHECK(NvBufSurfaceUnMapCudaBuffer(imported, 0) == 0, "release imported HIP mapping");
            CHECK(NvBufSurfaceMap(source, 0, -1, NVBUF_MAP_WRITE) == 0, "map source DMA buffer");
            for (uint32_t p = 0; p < exported.num_planes; p++) {
                unsigned char *pixels = source->surfaceList[0].mappedAddr.addr[p];
                CHECK(pixels != NULL, "source plane is mapped");
                if (pixels)
                    pixels[0] = (unsigned char)(0x31 + p);
            }
            CHECK(NvBufSurfaceUnMap(source, 0, -1) == 0, "unmap source DMA buffer");
            CHECK(NvBufSurfaceSyncForDevice(source, 0, -1) == 0, "sync source for device");
            CHECK(NvBufSurfaceSyncForCpu(imported, 0, -1) == 0, "sync import for CPU");
            CHECK(NvBufSurfaceMap(imported, 0, -1, NVBUF_MAP_READ) == 0, "map imported DMA buffer");
            for (uint32_t p = 0; p < exported.num_planes; p++) {
                unsigned char *pixels = imported->surfaceList[0].mappedAddr.addr[p];
                CHECK(pixels != NULL && pixels[0] == (unsigned char)(0x31 + p),
                      "import reads source plane bytes");
            }
            CHECK(NvBufSurfaceUnMap(imported, 0, -1) == 0, "unmap imported DMA buffer");
            CHECK(NvBufSurfaceDestroy(source) == 0, "destroy source before import");
            source = NULL;
            CHECK(NvBufSurfaceMap(imported, 0, -1, NVBUF_MAP_READ) == 0,
                  "import survives source destruction");
            CHECK(NvBufSurfaceUnMap(imported, 0, -1) == 0, "unmap after source destruction");
            CHECK(NvBufSurfaceDestroy(imported) == 0, "destroy imported device surface");
        }
        if (source)
            NvBufSurfaceDestroy(source);
    }
}

static void expect_egl_mapped(NvBufSurface *s, int index, const char *msg)
{
    uint32_t lo = (index == -1) ? 0 : (uint32_t)index;
    uint32_t hi = (index == -1) ? s->batchSize : (uint32_t)index + 1;
    for (uint32_t i = lo; i < hi; i++) {
        CHECK(s->surfaceList[i].mappedAddr.eglImage != NULL, msg);
        /* Frozen field is void* holding EGLImageKHR; EGL_NO_IMAGE_KHR is NULL. */
        CHECK(s->surfaceList[i].mappedAddr.eglImage != (void *)(intptr_t)-1,
              "eglImage not sentinel");
    }
}

static void expect_egl_cleared(NvBufSurface *s, int index, const char *msg)
{
    uint32_t lo = (index == -1) ? 0 : (uint32_t)index;
    uint32_t hi = (index == -1) ? s->batchSize : (uint32_t)index + 1;
    for (uint32_t i = lo; i < hi; i++)
        CHECK(s->surfaceList[i].mappedAddr.eglImage == NULL, msg);
}

/*
 * Contract (includes/nvbufsurface.h):
 *   NvBufSurfaceMapEglImage stores a real EGLImageKHR in mappedAddr.eglImage.
 *   UnMapEglImage destroys it. Host SYSTEM stays -1 (tested above).
 *   Device/VA (CUDA_DEVICE) maps on this box; SKIP without DRM/EGL.
 */
static void test_map_egl_device_or_skip(void)
{
#ifndef HAVE_SURFACE_VA
    printf("SKIP MapEglImage (surface VA backend disabled)\n");
    return;
#endif
    if (!have_drm_render()) {
        printf("SKIP MapEglImage (no DRM render node)\n");
        return;
    }
    if (!egl_gbm_probe()) {
        printf("SKIP MapEglImage (no GBM/EGL dma-buf import)\n");
        return;
    }

    NvBufSurface *s = make_device_surf(NVBUF_COLOR_FORMAT_NV12, 320, 240, 1, 0);
    if (!s) {
        printf("SKIP MapEglImage (CUDA_DEVICE/VA create failed)\n");
        return;
    }

    CHECK(s->memType == NVBUF_MEM_CUDA_DEVICE || s->memType == NVBUF_MEM_DEFAULT, "device memType");
    CHECK(s->surfaceList[0].mappedAddr.eglImage == NULL, "eglImage NULL before map");
    CHECK(NvBufSurfaceMapEglImage(s, 0) == 0, "MapEglImage NV12 device");
    expect_egl_mapped(s, 0, "NV12 mappedAddr.eglImage is EGLImageKHR");
    CHECK(NvBufSurfaceMapEglImage(s, 0) == 0, "MapEglImage idempotent");
    CHECK(NvBufSurfaceUnMapEglImage(s, 0) == 0, "UnMapEglImage NV12");
    expect_egl_cleared(s, 0, "eglImage NULL after unmap");
    CHECK(NvBufSurfaceUnMapEglImage(s, 0) == -1, "UnMapEglImage of unmapped");
    CHECK(NvBufSurfaceDestroy(s) == 0, "destroy NV12 after egl");

    s = make_device_surf(NVBUF_COLOR_FORMAT_NV12, 64, 64, 2, 0);
    if (!s) {
        printf("SKIP MapEglImage batch (CUDA_DEVICE create failed)\n");
        return;
    }
    CHECK(NvBufSurfaceMapEglImage(s, -1) == 0, "MapEglImage index -1");
    expect_egl_mapped(s, -1, "batch eglImage");
    CHECK(NvBufSurfaceUnMapEglImage(s, -1) == 0, "UnMapEglImage index -1");
    expect_egl_cleared(s, -1, "batch eglImage cleared");
    CHECK(NvBufSurfaceDestroy(s) == 0, "destroy batch");

    s = make_device_surf(NVBUF_COLOR_FORMAT_RGBA, 64, 64, 1, 0);
    if (!s) {
        printf("SKIP MapEglImage RGBA (CUDA_DEVICE create failed)\n");
        return;
    }
    CHECK(NvBufSurfaceMapEglImage(s, 0) == 0, "MapEglImage RGBA device");
    expect_egl_mapped(s, 0, "RGBA mappedAddr.eglImage is EGLImageKHR");
    CHECK(NvBufSurfaceUnMapEglImage(s, 0) == 0, "UnMapEglImage RGBA");
    expect_egl_cleared(s, 0, "RGBA eglImage cleared");
    CHECK(NvBufSurfaceDestroy(s) == 0, "destroy RGBA");
}

static void test_device_shadow_mapping(void)
{
    NvBufSurfaceCreateParams params = {0};
    params.width = 16;
    params.height = 16;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    params.isContiguous = true;
    NvBufSurface *surf = NULL;
    if (NvBufSurfaceCreate(&surf, 2, &params) != 0 || !surf) {
        printf("SKIP native shadow mapping without device surfaces\n");
        return;
    }
    params.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *host = NULL;
    if (NvBufSurfaceCreate(&host, 2, &params) != 0 || !host) {
        CHECK(false, "create host shadow-test source");
        NvBufSurfaceDestroy(surf);
        return;
    }
    CHECK(NvBufSurfaceMap(surf, 0, 0, NVBUF_MAP_WRITE) == 0, "native Y write map");
    memset(surf->surfaceList[0].mappedAddr.addr[0], 10, 16);
    CHECK(NvBufSurfaceMap(surf, 0, 1, NVBUF_MAP_WRITE) == 0, "native UV write map");
    memset(surf->surfaceList[0].mappedAddr.addr[1], 128, 8);
    CHECK(((uint8_t *)surf->surfaceList[0].mappedAddr.addr[0])[0] == 10,
          "UV mapping leaves Y pixels intact");
    CHECK(NvBufSurfaceMap(surf, 0, 0, NVBUF_MAP_READ) == 0, "nested read map");
    CHECK(NvBufSurfaceMap(surf, 0, 0, NVBUF_MAP_WRITE) == 0, "nested write map");
    ((uint8_t *)surf->surfaceList[0].mappedAddr.addr[0])[0] = 12;
    CHECK(NvBufSurfaceSyncForDevice(surf, 0, 0) == 0, "sync native edit to device");
    CHECK(NvBufSurfaceSyncForCpu(surf, 0, 0) == 0, "sync native shadow to CPU");
    CHECK(((uint8_t *)surf->surfaceList[0].mappedAddr.addr[0])[0] == 12,
          "sync refreshes native shadow");
    CHECK(NvBufSurfaceUnMap(surf, 0, 0) == 0, "unmap native plane");
    CHECK(NvBufSurfaceUnMap(surf, 0, 0) == 0, "unmap nested plane");
    CHECK(NvBufSurfaceUnMap(surf, 0, 0) == 0, "unmap original Y plane");
    CHECK(NvBufSurfaceUnMap(surf, 0, 1) == 0, "unmap native UV");
    CHECK(NvBufSurfaceMap(surf, 0, 0, NVBUF_MAP_WRITE) == 0, "write map before device update");
    CHECK(NvBufSurfaceMap(host, 0, 0, NVBUF_MAP_WRITE) == 0, "map host source");
    memset(host->surfaceList[0].mappedAddr.addr[0], 44, 16);
    CHECK(NvBufSurfaceUnMap(host, 0, 0) == 0, "unmap host source");
    CHECK(NvBufSurfaceCopy(host, surf) == 0, "device update while write mapped");
    CHECK(NvBufSurfaceSyncForCpu(surf, 0, 0) == 0, "refresh write-mapped shadow");
    CHECK(((uint8_t *)surf->surfaceList[0].mappedAddr.addr[0])[0] == 44,
          "sync for CPU observes device update on write map");
    CHECK(NvBufSurfaceSyncForDevice(surf, 0, 0) == 0, "sync refreshed shadow back");
    CHECK(NvBufSurfaceMap(host, 0, 0, NVBUF_MAP_WRITE) == 0, "remap host source");
    memset(host->surfaceList[0].mappedAddr.addr[0], 55, 16);
    CHECK(NvBufSurfaceUnMap(host, 0, 0) == 0, "unmap updated host source");
    CHECK(NvBufSurfaceCopy(host, surf) == 0, "newer device update before unmap");
    CHECK(NvBufSurfaceUnMap(surf, 0, 0) == 0, "unmap refreshed write map");
    CHECK(NvBufSurfaceMap(surf, 0, 0, NVBUF_MAP_READ) == 0, "read newer device pixels");
    CHECK(((uint8_t *)surf->surfaceList[0].mappedAddr.addr[0])[0] == 55,
          "unmap does not overwrite newer device pixels");
    CHECK(NvBufSurfaceUnMap(surf, 0, 0) == 0, "unmap newer device pixels");
    CHECK(NvBufSurfaceMap(surf, 0, 0, NVBUF_MAP_WRITE) == 0, "map before batch rollback");
    ((uint8_t *)surf->surfaceList[0].mappedAddr.addr[0])[0] = 77;
    uint32_t saved_offset = surf->surfaceList[1].planeParams.offset[0];
    surf->surfaceList[1].planeParams.offset[0] = UINT32_MAX;
    CHECK(NvBufSurfaceMap(surf, -1, 0, NVBUF_MAP_READ) != 0, "failed later map rolls back batch");
    surf->surfaceList[1].planeParams.offset[0] = saved_offset;
    CHECK(NvBufSurfaceUnMap(surf, 0, 0) == 0, "unmap original map after rollback");
    CHECK(NvBufSurfaceMap(surf, 0, 0, NVBUF_MAP_READ) == 0, "read native result");
    CHECK(((uint8_t *)surf->surfaceList[0].mappedAddr.addr[0])[0] == 77,
          "rollback preserves original nested write");
    uint8_t raw[16 * 16];
    memset(raw, 66, sizeof(raw));
    CHECK(Raw2NvBufSurface(raw, 0, 0, 16, 16, surf) == 0, "upload into read-mapped native plane");
    CHECK(((uint8_t *)surf->surfaceList[0].mappedAddr.addr[0])[0] == 66,
          "raw upload updates mapped shadow");
    CHECK(NvBufSurfaceSyncForDevice(surf, 0, 0) == 0, "commit raw upload to device");
    CHECK(NvBufSurfaceUnMap(surf, 0, 0) == 0, "unmap raw upload");
    CHECK(NvBufSurfaceMap(surf, 0, 0, NVBUF_MAP_READ) == 0, "read committed raw upload");
    CHECK(((uint8_t *)surf->surfaceList[0].mappedAddr.addr[0])[0] == 66,
          "raw upload survives read-mapped upload");
    CHECK(NvBufSurfaceUnMap(surf, 0, 0) == 0, "unmap committed raw upload");
    CHECK(NvBufSurfaceMap(surf, 1, 0, NVBUF_MAP_WRITE) == 0,
          "map borrowed contiguous item before destroy");
    ((uint8_t *)surf->surfaceList[1].mappedAddr.addr[0])[0] = 99;
    CHECK(NvBufSurfaceDestroy(host) == 0, "destroy host shadow-test source");
    CHECK(NvBufSurfaceDestroy(surf) == 0, "destroy mapped native batch");
}

int main(void)
{
    if (getenv("MAINSTREAM_REQUIRE_AMD")) {
        test_device_dmabuf_import();
        if (g_fail)
            fprintf(stderr, "%d AMD import checks failed\n", g_fail);
        else
            printf("nvbufsurface: AMD DMA buffer import passed\n");
        return g_fail ? 1 : 0;
    }
    test_create_destroy_system();
    test_create_rejects();
    test_map_memset_unmap();
    test_copy_and_raw();
    test_allocate_and_mapparams();
    test_size_only();
    test_ns_v1_and_deviceinfo();
    test_sync_argument_contract();
    test_rgba_and_gray();
    test_device_path_or_skip();
    test_device_shadow_mapping();
    test_device_dmabuf_import();
    test_map_egl_device_or_skip();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvbufsurface: all checks passed\n");
    return 0;
}
