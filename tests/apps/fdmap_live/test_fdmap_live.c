/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live: wrap an external DMABUF fd as NvBufSurface on this AMD box.
 *
 * Contract (src/libs/fdmap/nvbuf_fdmap.h, includes/nvbufsurface.h):
 *   nvbuf_fdmap_import(dmabuf_fd, hint, &surf)
 *     hint is a valid NvBufSurfaceMapParams (width/height/format/pitch)
 *   nvbuf_fdmap_from_fd(dmabuf_fd, &surf) — registry lookup of the wrap
 *   nvbuf_fdmap_destroy(surf)
 * Producer is a real DRM PRIME fd (GBM BO or dumb buffer), not malloc/memfd.
 * SKIP if no /dev/dri render node or export fails.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#include "nvbuf_fdmap.h"
#include "nvbufsurface.h"

#ifdef HAVE_GBM
#include <gbm.h>
#endif
#ifdef HAVE_LIBDRM
#include <drm.h>
#include <drm_mode.h>
#endif
#ifdef __linux__
#include <linux/dma-buf.h>
#endif

#define LIVE_W 64
#define LIVE_H 64

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    int drm_fd;
    int dmabuf_fd;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t size;
    NvBufSurfaceColorFormat format;
    const char *how;
    char path[PATH_MAX];
#ifdef HAVE_GBM
    struct gbm_device *gbm;
    struct gbm_bo *bo;
#endif
#ifdef HAVE_LIBDRM
    uint32_t dumb_handle;
#endif
} LiveDmaBuf;

static void live_reset(LiveDmaBuf *d)
{
    memset(d, 0, sizeof(*d));
    d->drm_fd = -1;
    d->dmabuf_fd = -1;
}

static void live_release(LiveDmaBuf *d)
{
    if (!d)
        return;
    if (d->dmabuf_fd >= 0)
        close(d->dmabuf_fd);
#ifdef HAVE_GBM
    if (d->bo)
        gbm_bo_destroy(d->bo);
    if (d->gbm)
        gbm_device_destroy(d->gbm);
#endif
#ifdef HAVE_LIBDRM
    if (d->drm_fd >= 0 && d->dumb_handle) {
        struct drm_mode_destroy_dumb dreq;
        memset(&dreq, 0, sizeof(dreq));
        dreq.handle = d->dumb_handle;
        (void)ioctl(d->drm_fd, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
    }
#endif
    if (d->drm_fd >= 0)
        close(d->drm_fd);
    live_reset(d);
}

static int fd_is_dmabuf(int fd)
{
#ifdef DMA_BUF_IOCTL_SYNC
    struct dma_buf_sync sync;
    memset(&sync, 0, sizeof(sync));
    sync.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW;
    if (ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync) == 0) {
        sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW;
        (void)ioctl(fd, DMA_BUF_IOCTL_SYNC, &sync);
        return 1;
    }
    /* ENOTTY: not a dma-buf (memfd/pipe/etc). Other errors still a dmabuf. */
    return errno != ENOTTY;
#else
    (void)fd;
    return 0;
#endif
}

static int dmabuf_size(int fd, uint32_t *out)
{
    off_t sz = lseek(fd, 0, SEEK_END);
    if (sz <= 0)
        return -1;
    *out = (uint32_t)sz;
    return 0;
}

#ifdef HAVE_GBM
static int export_gbm(const char *path, LiveDmaBuf *out)
{
    static const uint32_t fmts[] = {GBM_FORMAT_ABGR8888, GBM_FORMAT_ARGB8888};
    static const NvBufSurfaceColorFormat nvfmt[] = {NVBUF_COLOR_FORMAT_RGBA,
                                                    NVBUF_COLOR_FORMAT_BGRA};
    int drm = open(path, O_RDWR | O_CLOEXEC);
    if (drm < 0)
        return -1;
    struct gbm_device *gbm = gbm_create_device(drm);
    if (!gbm) {
        close(drm);
        return -1;
    }
    const uint32_t usage[] = {GBM_BO_USE_LINEAR | GBM_BO_USE_RENDERING, GBM_BO_USE_LINEAR};
    for (unsigned u = 0; u < sizeof(usage) / sizeof(usage[0]); u++) {
        for (unsigned f = 0; f < sizeof(fmts) / sizeof(fmts[0]); f++) {
            struct gbm_bo *bo = gbm_bo_create(gbm, LIVE_W, LIVE_H, fmts[f], usage[u]);
            if (!bo)
                continue;
            int prime = gbm_bo_get_fd(bo);
            if (prime < 0) {
                gbm_bo_destroy(bo);
                continue;
            }
            uint32_t sz = 0;
            if (dmabuf_size(prime, &sz) != 0 || !fd_is_dmabuf(prime)) {
                close(prime);
                gbm_bo_destroy(bo);
                continue;
            }
            live_reset(out);
            snprintf(out->path, sizeof(out->path), "%s", path);
            out->drm_fd = drm;
            out->dmabuf_fd = prime;
            out->width = gbm_bo_get_width(bo);
            out->height = gbm_bo_get_height(bo);
            out->pitch = gbm_bo_get_stride(bo);
            out->size = sz;
            out->format = nvfmt[f];
            out->how = "GBM";
            out->gbm = gbm;
            out->bo = bo;
            return 0;
        }
    }
    gbm_device_destroy(gbm);
    close(drm);
    return -1;
}
#else
static int export_gbm(const char *path, LiveDmaBuf *out)
{
    (void)path;
    (void)out;
    return -1;
}
#endif

#ifdef HAVE_LIBDRM
static int export_dumb(const char *path, LiveDmaBuf *out)
{
    int drm = open(path, O_RDWR | O_CLOEXEC);
    if (drm < 0)
        return -1;
    struct drm_mode_create_dumb creq;
    memset(&creq, 0, sizeof(creq));
    creq.width = LIVE_W;
    creq.height = LIVE_H;
    creq.bpp = 32;
    if (ioctl(drm, DRM_IOCTL_MODE_CREATE_DUMB, &creq) != 0) {
        close(drm);
        return -1;
    }
    struct drm_prime_handle pr;
    memset(&pr, 0, sizeof(pr));
    pr.handle = creq.handle;
    pr.flags = DRM_CLOEXEC | DRM_RDWR;
    if (ioctl(drm, DRM_IOCTL_PRIME_HANDLE_TO_FD, &pr) != 0 || pr.fd < 0) {
        struct drm_mode_destroy_dumb dreq;
        memset(&dreq, 0, sizeof(dreq));
        dreq.handle = creq.handle;
        (void)ioctl(drm, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
        close(drm);
        return -1;
    }
    uint32_t sz = 0;
    if (dmabuf_size(pr.fd, &sz) != 0 || !fd_is_dmabuf(pr.fd)) {
        close(pr.fd);
        struct drm_mode_destroy_dumb dreq;
        memset(&dreq, 0, sizeof(dreq));
        dreq.handle = creq.handle;
        (void)ioctl(drm, DRM_IOCTL_MODE_DESTROY_DUMB, &dreq);
        close(drm);
        return -1;
    }
    live_reset(out);
    snprintf(out->path, sizeof(out->path), "%s", path);
    out->drm_fd = drm;
    out->dmabuf_fd = pr.fd;
    out->width = creq.width;
    out->height = creq.height;
    out->pitch = creq.pitch;
    out->size = sz;
    out->format = NVBUF_COLOR_FORMAT_RGBA;
    out->how = "DRM-dumb";
    out->dumb_handle = creq.handle;
    return 0;
}
#else
static int export_dumb(const char *path, LiveDmaBuf *out)
{
    (void)path;
    (void)out;
    return -1;
}
#endif

static int cmp_path(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static int list_render_nodes(char **paths, int max)
{
    DIR *d = opendir("/dev/dri");
    if (!d)
        return 0;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) && n < max) {
        if (strncmp(e->d_name, "renderD", 7) != 0)
            continue;
        char buf[PATH_MAX];
        if (snprintf(buf, sizeof(buf), "/dev/dri/%s", e->d_name) >= (int)sizeof(buf))
            continue;
        paths[n] = strdup(buf);
        if (paths[n])
            n++;
    }
    closedir(d);
    qsort(paths, (size_t)n, sizeof(paths[0]), cmp_path);
    return n;
}

static int export_live_dmabuf(LiveDmaBuf *out)
{
    char *nodes[16];
    int n = list_render_nodes(nodes, 16);
    if (n == 0)
        return -2; /* no render node */
    int rc = -1;
    for (int i = 0; i < n && rc != 0; i++)
        rc = export_gbm(nodes[i], out);
    for (int i = 0; i < n && rc != 0; i++)
        rc = export_dumb(nodes[i], out);
    for (int i = 0; i < n; i++)
        free(nodes[i]);
    return rc;
}

static int paint_dmabuf(const LiveDmaBuf *d)
{
    void *p = mmap(NULL, d->size, PROT_READ | PROT_WRITE, MAP_SHARED, d->dmabuf_fd, 0);
    if (p == MAP_FAILED)
        return -1;
#ifdef DMA_BUF_IOCTL_SYNC
    struct dma_buf_sync sync;
    memset(&sync, 0, sizeof(sync));
    sync.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW;
    (void)ioctl(d->dmabuf_fd, DMA_BUF_IOCTL_SYNC, &sync);
#endif
    uint8_t *base = (uint8_t *)p;
    for (uint32_t y = 0; y < d->height; y++) {
        for (uint32_t x = 0; x < d->width; x++) {
            uint8_t *px = base + y * d->pitch + x * 4;
            px[0] = 0x3C;
            px[1] = 0x11;
            px[2] = 0x22;
            px[3] = 0xFF;
        }
    }
#ifdef DMA_BUF_IOCTL_SYNC
    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW;
    (void)ioctl(d->dmabuf_fd, DMA_BUF_IOCTL_SYNC, &sync);
#endif
    munmap(p, d->size);
    return 0;
}

static void fill_hint(const LiveDmaBuf *d, NvBufSurfaceMapParams *hint)
{
    memset(hint, 0, sizeof(*hint));
    hint->num_planes = 1;
    hint->gpuId = 0;
    hint->fd = (uint64_t)d->dmabuf_fd;
    hint->totalSize = d->size;
    hint->memType = NVBUF_MEM_DEFAULT;
    hint->layout = NVBUF_LAYOUT_PITCH;
    hint->colorFormat = d->format;
    hint->planes[0].width = d->width;
    hint->planes[0].height = d->height;
    hint->planes[0].pitch = d->pitch;
    hint->planes[0].offset = 0;
    hint->planes[0].psize = d->size;
}

int main(void)
{
    LiveDmaBuf dma;
    live_reset(&dma);
    int exp = export_live_dmabuf(&dma);
    if (exp == -2) {
        printf("SKIP no DRM render node (/dev/dri/renderD*)\n");
        return 0;
    }
    if (exp != 0 || dma.dmabuf_fd < 0) {
        printf("SKIP DMABUF export failed (no GBM/VA/dumb buffer)\n");
        return 0;
    }
    if (!fd_is_dmabuf(dma.dmabuf_fd)) {
        live_release(&dma);
        printf("SKIP exported fd is not a dma-buf\n");
        return 0;
    }
    CHECK(dma.width == LIVE_W && dma.height == LIVE_H, "export dims");
    CHECK(dma.pitch >= dma.width * 4, "export pitch");
    CHECK(paint_dmabuf(&dma) == 0, "cpu paint dmabuf");

    NvBufSurfaceMapParams hint;
    fill_hint(&dma, &hint);

    /* A packed RGBA DMABUF has one plane with enough bytes for every row. */
    NvBufSurfaceMapParams bad = hint;
    NvBufSurface *rejected = NULL;
    bad.num_planes = 2;
    CHECK(nvbuf_fdmap_import(dma.dmabuf_fd, &bad, &rejected) != 0 && rejected == NULL,
          "reject plane count inconsistent with RGBA format");
    if (rejected)
        nvbuf_fdmap_destroy(rejected);
    bad = hint;
    rejected = NULL;
    bad.planes[0].pitch = bad.planes[0].width * 4 - 1;
    CHECK(nvbuf_fdmap_import(dma.dmabuf_fd, &bad, &rejected) != 0 && rejected == NULL,
          "reject pitch shorter than packed RGBA row");
    if (rejected)
        nvbuf_fdmap_destroy(rejected);
    bad = hint;
    rejected = NULL;
    bad.planes[0].psize = bad.planes[0].pitch * bad.planes[0].height - 1;
    CHECK(nvbuf_fdmap_import(dma.dmabuf_fd, &bad, &rejected) != 0 && rejected == NULL,
          "reject plane size shorter than pitched rows");
    if (rejected)
        nvbuf_fdmap_destroy(rejected);

    int verify_fd = dup(dma.dmabuf_fd);
    CHECK(verify_fd >= 0, "retain producer fd for verification");
    if (verify_fd < 0) {
        live_release(&dma);
        return 1;
    }

    NvBufSurface *surf = NULL;
    if (nvbuf_fdmap_import(dma.dmabuf_fd, &hint, &surf) != 0 || !surf) {
        fprintf(stderr, "FAIL import of exported %s DMABUF\n", dma.how);
        close(verify_fd);
        live_release(&dma);
        return 1;
    }

    CHECK(surf->isImportedBuf, "import owns its wrapper");
    CHECK(surf->surfaceList != NULL, "surfaceList");
    CHECK(surf->batchSize >= 1 && surf->numFilled >= 1, "batch filled");
    CHECK(surf->surfaceList[0].width == hint.planes[0].width, "width");
    CHECK(surf->surfaceList[0].height == hint.planes[0].height, "height");
    CHECK(surf->surfaceList[0].colorFormat == hint.colorFormat, "format");
    CHECK(surf->surfaceList[0].pitch == hint.planes[0].pitch, "surface pitch");
    const NvBufSurfacePlaneParams *planes = &surf->surfaceList[0].planeParams;
    CHECK(planes->num_planes == hint.num_planes, "plane count");
    CHECK(planes->width[0] == hint.planes[0].width, "plane width");
    CHECK(planes->height[0] == hint.planes[0].height, "plane height");
    CHECK(planes->pitch[0] == hint.planes[0].pitch, "plane pitch");
    CHECK(planes->offset[0] == hint.planes[0].offset, "plane offset");
    CHECK(planes->psize[0] == hint.planes[0].psize, "plane size");
    CHECK(planes->bytesPerPix[0] == 4, "packed RGBA bytes per pixel");

    NvBufSurfaceMapParams imported = {0};
    int owned_fd = -1;
    CHECK(NvBufSurfaceGetMapParams(surf, 0, &imported) == 0, "get imported map params");
    owned_fd = (int)imported.fd;
    CHECK(owned_fd >= 0 && owned_fd != dma.dmabuf_fd, "import duplicates producer fd");
    CHECK(imported.num_planes == hint.num_planes, "map params plane count");
    CHECK(imported.totalSize == hint.totalSize, "map params total size");
    CHECK(imported.planes[0].width == hint.planes[0].width &&
              imported.planes[0].height == hint.planes[0].height &&
              imported.planes[0].pitch == hint.planes[0].pitch &&
              imported.planes[0].offset == hint.planes[0].offset &&
              imported.planes[0].psize == hint.planes[0].psize,
          "map params preserve plane geometry");
    const char *producer = dma.how;
    char producer_path[PATH_MAX];
    snprintf(producer_path, sizeof(producer_path), "%s", dma.path);
    uint32_t buffer_size = dma.size;
    live_release(&dma); /* The wrapper must own the DMABUF after GBM BO teardown. */

    NvBufSurface *found = NULL;
    CHECK(nvbuf_fdmap_from_fd(verify_fd, &found) == 0 && found == surf,
          "lookup survives producer BO destruction");
    close(verify_fd);

    int mapped = NvBufSurfaceMap(surf, 0, 0, NVBUF_MAP_READ_WRITE) == 0;
    CHECK(mapped, "map imported live DMABUF");
    if (mapped) {
        uint8_t *q = (uint8_t *)surf->surfaceList[0].mappedAddr.addr[0];
        CHECK(q != NULL, "mapped addr");
        if (q) {
            CHECK(q[0] == 0x3C && q[1] == 0x11 && q[2] == 0x22 && q[3] == 0xFF,
                  "wrapped dmabuf pixels");
            q[0] = 0x7E;
        }
        CHECK(NvBufSurfaceUnMap(surf, 0, 0) == 0, "unmap imported live DMABUF");
        void *check = mmap(NULL, buffer_size, PROT_READ, MAP_SHARED, owned_fd, 0);
        CHECK(check != MAP_FAILED, "map imported DMABUF after producer teardown");
        if (check != MAP_FAILED) {
            CHECK(((uint8_t *)check)[0] == 0x7E, "write through imported DMABUF");
            munmap(check, buffer_size);
        }
    }

    int post_destroy_fd = dup(owned_fd);
    CHECK(post_destroy_fd >= 0, "retain DMABUF for post-destroy lookup");
    nvbuf_fdmap_destroy(surf);
    CHECK(fcntl(owned_fd, F_GETFD) == -1 && errno == EBADF, "destroy closes owned fd");
    if (post_destroy_fd >= 0) {
        NvBufSurface *gone = (NvBufSurface *)(uintptr_t)1;
        CHECK(nvbuf_fdmap_from_fd(post_destroy_fd, &gone) != 0 && gone == NULL,
              "lookup removed after destroy");
        close(post_destroy_fd);
    }

    if (g_fail) {
        fprintf(stderr, "%d FAIL (imported via %s %s)\n", g_fail, producer, producer_path);
        return 1;
    }
    printf("fdmap live: imported %ux%u format=%d via %s %s; mapped and wrote through\n",
           hint.planes[0].width, hint.planes[0].height, (int)hint.colorFormat, producer,
           producer_path);
    return 0;
}
