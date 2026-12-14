/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract: includes/nvbufsurface.h NvBufSurfaceFromFd / GetMapParams
 * plus fdmap import of a VA-exported DMABUF. SKIP if CUDA_DEVICE alloc fails.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "nvbuf_fdmap.h"
#include "nvbufsurface.h"

#ifdef MAINSTREAM_HAVE_VA
#include "../surface/nvbufsurface_priv.h"
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static NvBufSurface *make_dev(uint32_t w, uint32_t h)
{
    NvBufSurface *s = NULL;
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = w;
    p.height = h;
    p.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    const char *device = getenv("MAINSTREAM_GPU_ID");
    p.gpuId = device ? (uint32_t)strtoul(device, NULL, 10) : 0;
    if (NvBufSurfaceCreate(&s, 1, &p) != 0)
        return NULL;
    return s;
}

static void test_external_memfd_import(void)
{
#ifdef __linux__
    const uint32_t width = 16, height = 8, pitch = 64, size = pitch * height;
    NvBufSurfaceMapParams mp;
    NvBufSurfaceMapParams roundtrip;
    NvBufSurface *imported = NULL, *found = NULL, *wrapped = NULL, *wrapped2 = NULL;
    uint8_t *pixels;
    int fd = memfd_create("nvbuf-external", MFD_CLOEXEC);
    int owned_fd;

    CHECK(fd >= 0, "create external memfd");
    if (fd < 0)
        return;
    CHECK(ftruncate(fd, size) == 0, "size external memfd");
    pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    CHECK(pixels != MAP_FAILED, "map external memfd");
    if (pixels == MAP_FAILED) {
        close(fd);
        return;
    }
    memset(pixels, 0x2a, size);
    memset(&mp, 0, sizeof(mp));
    mp.fd = (uint64_t)fd;
    mp.num_planes = 1;
    mp.totalSize = size;
    mp.memType = NVBUF_MEM_SYSTEM;
    mp.layout = NVBUF_LAYOUT_PITCH;
    mp.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    mp.planes[0].width = width;
    mp.planes[0].height = height;
    mp.planes[0].pitch = pitch;
    mp.planes[0].psize = size;

    {
        NvBufSurfaceMapParams bad = mp;
        bad.planes[0].psize = size + 1;
        CHECK(NvBufSurfaceImport(&imported, &bad) != 0 && imported == NULL,
              "reject plane beyond external fd size");
        bad = mp;
        bad.layout = NVBUF_LAYOUT_BLOCK_LINEAR;
        CHECK(NvBufSurfaceImport(&imported, &bad) != 0 && imported == NULL,
              "reject non-linear external layout");
        bad = mp;
        bad.memType = NVBUF_MEM_CUDA_DEVICE;
        CHECK(NvBufSurfaceImport(&imported, &bad) != 0 && imported == NULL,
              "device import must not silently return host memory");
    }
    CHECK(NvBufSurfaceImport(&imported, &mp) == 0, "import external memfd");
    CHECK(imported != NULL && imported->isImportedBuf, "independent imported surface");
    if (imported) {
        CHECK(imported->memType == NVBUF_MEM_SYSTEM, "host import memory type");
        CHECK(imported->surfaceList[0].planeParams.pitch[0] == pitch, "import pitch preserved");
        CHECK(NvBufSurfaceGetMapParams(imported, 0, &roundtrip) == 0, "get imported map params");
        owned_fd = (int)roundtrip.fd;
        CHECK(owned_fd >= 0 && owned_fd != fd, "import owns a distinct fd");
        CHECK(NvBufSurfaceFromFd(owned_fd, (void **)&found) == 0 && found == imported,
              "lookup imported surface by its fd");
        CHECK(NvBufSurfaceMap(imported, 0, 0, NVBUF_MAP_READ_WRITE) == 0,
              "map imported external memory");
        if (imported->surfaceList[0].mappedAddr.addr[0]) {
            uint8_t *mapped = imported->surfaceList[0].mappedAddr.addr[0];
            CHECK(mapped[0] == 0x2a, "import reads original bytes");
            mapped[0] = 0x5c;
            CHECK(pixels[0] == 0x5c, "import writes through same memory");
        }
        CHECK(NvBufSurfaceUnMap(imported, 0, 0) == 0, "unmap import");
        close(fd);
        fd = -1;
        CHECK(NvBufSurfaceMap(imported, 0, 0, NVBUF_MAP_READ) == 0,
              "import survives caller fd close");
        CHECK(NvBufSurfaceUnMap(imported, 0, 0) == 0, "unmap after fd close");
        NvBufSurfaceDestroy(imported);
        CHECK(fcntl(owned_fd, F_GETFD) == -1 && errno == EBADF, "destroy closes owned fd");
    }

    /* fdmap helper must also create and find an external wrapper. */
    fd = memfd_create("nvbuf-fdmap", MFD_CLOEXEC);
    CHECK(fd >= 0 && ftruncate(fd, size) == 0, "create fdmap memfd");
    if (fd >= 0) {
        mp.fd = (uint64_t)fd;
        mp.colorFormat = NVBUF_COLOR_FORMAT_NV12;
        mp.num_planes = 2;
        mp.totalSize = 192;
        mp.planes[0].pitch = 16;
        mp.planes[0].psize = 128;
        mp.planes[1].width = 8;
        mp.planes[1].height = 4;
        mp.planes[1].pitch = 16;
        mp.planes[1].offset = 128;
        mp.planes[1].psize = 64;
        {
            NvBufSurface *device_import = NULL;
            mp.memType = NVBUF_MEM_CUDA_DEVICE;
            int rc = nvbuf_fdmap_import(fd, &mp, &device_import);
            CHECK(rc != 0 && device_import == NULL, "fdmap device import rejects a regular memfd");
            if (device_import)
                nvbuf_fdmap_destroy(device_import);
            mp.memType = NVBUF_MEM_SYSTEM;
        }
        CHECK(nvbuf_fdmap_import(fd, &mp, &wrapped) == 0, "fdmap import NV12 memfd");
        if (wrapped) {
            uint8_t sample = 0;
            CHECK(NvBufSurfaceMap(wrapped, 0, -1, NVBUF_MAP_READ_WRITE) == 0,
                  "map both imported NV12 planes");
            if (wrapped->surfaceList[0].mappedAddr.addr[1]) {
                uint8_t *chroma = wrapped->surfaceList[0].mappedAddr.addr[1];
                chroma[0] = 0x7d;
                CHECK(pread(fd, &sample, 1, 128) == 1 && sample == 0x7d,
                      "chroma plane uses external offset");
            }
            CHECK(NvBufSurfaceUnMap(wrapped, 0, -1) == 0, "unmap NV12 planes");
        }
        CHECK(wrapped != NULL, "fdmap wrapper exists");
        found = NULL;
        CHECK(nvbuf_fdmap_from_fd(fd, &found) == 0 && found == wrapped,
              "fdmap registry finds external wrapper");
        CHECK(nvbuf_fdmap_import(fd, &mp, &wrapped2) == 0, "second fdmap import");
        found = NULL;
        CHECK(nvbuf_fdmap_from_fd(fd, &found) == 0 && found == wrapped2,
              "latest wrapper found first");
        if (wrapped2)
            nvbuf_fdmap_destroy(wrapped2);
        found = NULL;
        CHECK(nvbuf_fdmap_from_fd(fd, &found) == 0 && found == wrapped,
              "earlier wrapper remains after second destroy");
        {
            int old_fd = fd;
            int unrelated;
            close(fd);
            unrelated = memfd_create("nvbuf-unrelated", MFD_CLOEXEC);
            CHECK(unrelated >= 0, "create unrelated memfd");
            if (unrelated >= 0) {
                if (unrelated != old_fd) {
                    CHECK(dup2(unrelated, old_fd) == old_fd, "reuse original fd number");
                    close(unrelated);
                }
                found = NULL;
                CHECK(nvbuf_fdmap_from_fd(old_fd, &found) != 0 && found == NULL,
                      "reused fd number does not find stale wrapper");
                close(old_fd);
            }
            fd = -1;
        }
        if (wrapped)
            nvbuf_fdmap_destroy(wrapped);
    }
    munmap(pixels, size);
#else
    printf("host memfd import test requires Linux\n");
#endif
}

static void test_device_nv12_planes(uint32_t gpu_id)
{
    NvBufSurfaceCreateParams create = {0};
    create.width = 64;
    create.height = 64;
    create.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    create.layout = NVBUF_LAYOUT_PITCH;
    create.memType = NVBUF_MEM_CUDA_DEVICE;
    create.gpuId = gpu_id;
    NvBufSurface *producer = NULL;
    CHECK(NvBufSurfaceCreate(&producer, 1, &create) == 0 && producer != NULL,
          "create two-plane device producer");
    if (!producer)
        return;

    NvBufSurfaceMapParams source = {0}, roundtrip = {0};
    CHECK(NvBufSurfaceGetMapParams(producer, 0, &source) == 0,
          "export two-plane device map params");
    CHECK(source.num_planes == 2, "NV12 exports two planes");
    if (source.num_planes != 2) {
        NvBufSurfaceDestroy(producer);
        return;
    }
    int lookup_fd = dup((int)source.fd);
    CHECK(lookup_fd >= 0, "retain NV12 lookup fd");
    NvBufSurface *wrapped = NULL;
    CHECK(nvbuf_fdmap_import((int)source.fd, &source, &wrapped) == 0 && wrapped != NULL,
          "import two-plane device DMABUF");
    if (!wrapped) {
        if (lookup_fd >= 0)
            close(lookup_fd);
        NvBufSurfaceDestroy(producer);
        return;
    }
    const NvBufSurfacePlaneParams *pp = &wrapped->surfaceList[0].planeParams;
    CHECK(pp->num_planes == 2, "wrapped NV12 plane count");
    CHECK(pp->bytesPerPix[0] == 1 && pp->bytesPerPix[1] == 2, "wrapped NV12 plane bytes per pixel");
    for (uint32_t i = 0; i < 2; i++) {
        CHECK(pp->width[i] == source.planes[i].width && pp->height[i] == source.planes[i].height &&
                  pp->pitch[i] == source.planes[i].pitch &&
                  pp->offset[i] == source.planes[i].offset &&
                  pp->psize[i] == source.planes[i].psize,
              "wrapped NV12 plane metadata matches export");
    }
    CHECK(NvBufSurfaceGetMapParams(wrapped, 0, &roundtrip) == 0, "roundtrip two-plane map params");
    CHECK(roundtrip.num_planes == source.num_planes && roundtrip.totalSize == source.totalSize &&
              roundtrip.planes[1].offset == source.planes[1].offset &&
              roundtrip.planes[1].pitch == source.planes[1].pitch &&
              roundtrip.planes[1].psize == source.planes[1].psize,
          "roundtrip chroma plane metadata");
    int owned_fd = (int)roundtrip.fd;
    NvBufSurfaceDestroy(producer);
    NvBufSurface *found = NULL;
    CHECK(lookup_fd >= 0 && nvbuf_fdmap_from_fd(lookup_fd, &found) == 0 && found == wrapped,
          "NV12 lookup survives producer destruction");
    if (lookup_fd >= 0)
        close(lookup_fd);
    CHECK(NvBufSurfaceMap(wrapped, 0, 1, NVBUF_MAP_READ_WRITE) == 0,
          "map NV12 chroma after producer destruction");
    if (wrapped->surfaceList[0].mappedAddr.addr[1]) {
        uint8_t *chroma = wrapped->surfaceList[0].mappedAddr.addr[1];
        chroma[0] = 0x6b;
        CHECK(NvBufSurfaceUnMap(wrapped, 0, 1) == 0, "unmap NV12 chroma");
        uint8_t *check = mmap(NULL, source.totalSize, PROT_READ, MAP_SHARED, owned_fd, 0);
        CHECK(check != MAP_FAILED, "map NV12 backing FD for chroma verification");
        if (check != MAP_FAILED) {
            CHECK(check[source.planes[1].offset] == 0x6b, "chroma mapping uses its plane offset");
            munmap(check, source.totalSize);
        }
    }
    else {
        CHECK(0, "mapped NV12 chroma address");
    }
    nvbuf_fdmap_destroy(wrapped);
    CHECK(fcntl(owned_fd, F_GETFD) == -1 && errno == EBADF, "destroy closes imported NV12 fd");
}

int main(void)
{
    test_external_memfd_import();
    {
        NvBufSurfaceMapParams dummy;
        NvBufSurface *bad = NULL;
        memset(&dummy, 0, sizeof(dummy));
        nvbuf_fdmap_destroy(NULL);
        CHECK(nvbuf_fdmap_import(0, &dummy, NULL) != 0, "import rejects NULL out");
        CHECK(nvbuf_fdmap_import(-1, &dummy, &bad) != 0 && bad == NULL,
              "import rejects negative fd");
        CHECK(nvbuf_fdmap_import(0, NULL, &bad) != 0 && bad == NULL, "import rejects NULL hint");
        CHECK(nvbuf_fdmap_from_fd(-1, &bad) != 0, "from_fd rejects negative fd");
        CHECK(nvbuf_fdmap_from_fd(0, NULL) != 0, "from_fd rejects NULL out");
        CHECK(nvbuf_fdmap_from_fd(999999, &bad) != 0, "from_fd rejects closed/bad fd");
    }
    NvBufSurface *orig = make_dev(64, 64);
    if (!orig) {
        if (g_fail) {
            fprintf(stderr, "%d FAIL\n", g_fail);
            return 1;
        }
        printf("nvbuf_fdmap: host import ok; VA/HIP surface unavailable\n");
        return 0;
    }
    test_device_nv12_planes(orig->gpuId);
    NvBufSurfaceMapParams mp;
    memset(&mp, 0, sizeof(mp));
    CHECK(NvBufSurfaceGetMapParams(orig, 0, &mp) == 0, "GetMapParams");
    CHECK(mp.fd != 0, "dmabuf fd");

    NvBufSurface *found = NULL;
    CHECK(NvBufSurfaceFromFd((int)mp.fd, (void **)&found) == 0, "FromFd live");
    CHECK(found == orig, "FromFd is creator");

    NvBufSurface *imp = NULL;
    CHECK(nvbuf_fdmap_import((int)mp.fd, &mp, &imp) == 0, "import");
    CHECK(imp != NULL && imp != orig, "wrap is new");
    if (imp) {
        NvBufSurfaceMapParams imported_params;
        NvBufSurface *owned_found = NULL;
        CHECK(NvBufSurfaceGetMapParams(imp, 0, &imported_params) == 0,
              "export fdmap import parameters");
        CHECK(imported_params.fd != mp.fd, "fdmap import owns a distinct descriptor");
        CHECK(NvBufSurfaceFromFd((int)imported_params.fd, (void **)&owned_found) == 0 &&
                  owned_found == imp,
              "public FromFd resolves fdmap imported descriptor");
    }
    NvBufSurface *found2 = NULL;
    CHECK(nvbuf_fdmap_from_fd((int)mp.fd, &found2) == 0, "fdmap from_fd");
    CHECK(found2 == imp, "registry prefers wrap");

    CHECK(NvBufSurfaceMap(orig, 0, 0, NVBUF_MAP_READ_WRITE) == 0, "map orig");
    uint8_t *p = (uint8_t *)orig->surfaceList[0].mappedAddr.addr[0];
    uint32_t pitch = orig->surfaceList[0].planeParams.pitch[0];
    for (uint32_t y = 0; y < 64; y++)
        for (uint32_t x = 0; x < 64; x++) {
            uint8_t *px = p + y * pitch + x * 4;
            px[0] = 0x3C;
            px[1] = 0x11;
            px[2] = 0x22;
            px[3] = 0xFF;
        }
    NvBufSurfaceUnMap(orig, 0, 0);
    CHECK(NvBufSurfaceSyncForDevice(orig, 0, -1) == 0, "sync dev");
    CHECK(NvBufSurfaceSyncForCpu(imp, 0, -1) == 0, "sync cpu wrap");
    CHECK(NvBufSurfaceMap(imp, 0, 0, NVBUF_MAP_READ) == 0, "map wrap");
    uint8_t *q = (uint8_t *)imp->surfaceList[0].mappedAddr.addr[0];
    CHECK(q[0] == 0x3C && q[1] == 0x11, "same dmabuf pixels");
    NvBufSurfaceUnMap(imp, 0, 0);

#ifdef MAINSTREAM_HAVE_VA
    NvBufBatch *bi = nvbuf_batch_from_pub(imp);
    void *hip = NULL;
    if (bi && bi->items[0].va && nv_va_surface_hip_acquire(bi->items[0].va, &hip, 0) == NV_VA_OK &&
        hip) {
        printf("gpu fdmap HIP import ptr=%p\n", hip);
        CHECK(hip != NULL, "hip acquire imported");
    }
    else {
        printf("gpu fdmap: CPU dmabuf roundtrip only (no HIP import)\n");
    }
#endif

    nvbuf_fdmap_destroy(imp);
    NvBufSurfaceDestroy(orig);
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvbuf_fdmap: ok\n");
    return 0;
}
