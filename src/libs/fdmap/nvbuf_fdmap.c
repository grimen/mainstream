/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvbuf_fdmap — wrap external DMABUF as NvBufSurface (frozen FromFd/Import).
 */
#include "nvbuf_fdmap.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "../surface/nvbufsurface_priv.h"

typedef struct FdWrap {
    NvBufSurface *surf;
    dev_t dev;
    ino_t ino;
    struct FdWrap *next;
} FdWrap;

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static FdWrap *g_wraps;

static int wrap_add(int fd, NvBufSurface *surf)
{
    struct stat st;
    FdWrap *w;
    if (fstat(fd, &st) != 0)
        return -1;
    w = calloc(1, sizeof(*w));
    if (!w)
        return -1;
    w->surf = surf;
    w->dev = st.st_dev;
    w->ino = st.st_ino;
    pthread_mutex_lock(&g_mu);
    w->next = g_wraps;
    g_wraps = w;
    pthread_mutex_unlock(&g_mu);
    return 0;
}

static void wrap_del(NvBufSurface *surf)
{
    pthread_mutex_lock(&g_mu);
    FdWrap **pp = &g_wraps;
    while (*pp) {
        if ((*pp)->surf == surf) {
            FdWrap *old = *pp;
            *pp = old->next;
            free(old);
            break;
        }
        pp = &(*pp)->next;
    }
    pthread_mutex_unlock(&g_mu);
}

static NvBufSurface *wrap_find(int fd)
{
    struct stat st;
    NvBufSurface *surf = NULL;
    if (fd < 0 || fstat(fd, &st) != 0)
        return NULL;
    pthread_mutex_lock(&g_mu);
    for (FdWrap *w = g_wraps; w; w = w->next) {
        if (w->dev == st.st_dev && w->ino == st.st_ino) {
            surf = w->surf;
            break;
        }
    }
    pthread_mutex_unlock(&g_mu);
    return surf;
}

static int import_host(int dmabuf_fd, const NvBufSurfaceMapParams *hint, NvBufSurface **out)
{
    NvBufSurfaceMapParams params;
    if (dmabuf_fd < 0 || !hint || !out || hint->memType != NVBUF_MEM_SYSTEM)
        return -1;
    params = *hint;
    params.fd = (uint64_t)dmabuf_fd;
    if (NvBufSurfaceImport(out, &params) != 0)
        return -1;
    if (wrap_add(dmabuf_fd, *out) != 0) {
        NvBufSurfaceDestroy(*out);
        *out = NULL;
        return -1;
    }
    return 0;
}

#ifndef MAINSTREAM_HAVE_VA
int nvbuf_fdmap_import(int dmabuf_fd, const NvBufSurfaceMapParams *hint, NvBufSurface **out)
{
    return import_host(dmabuf_fd, hint, out);
}
int nvbuf_fdmap_from_fd(int dmabuf_fd, NvBufSurface **out)
{
    if (dmabuf_fd < 0 || !out)
        return -1;
    *out = wrap_find(dmabuf_fd);
    return *out ? 0 : NvBufSurfaceFromFd(dmabuf_fd, (void **)out);
}
void nvbuf_fdmap_destroy(NvBufSurface *surf)
{
    wrap_del(surf);
    NvBufSurfaceDestroy(surf);
}
#else

int nvbuf_fdmap_import(int dmabuf_fd, const NvBufSurfaceMapParams *hint, NvBufSurface **out)
{
    if (dmabuf_fd < 0 || !hint || !out || hint->num_planes == 0 ||
        hint->num_planes > NVBUF_MAX_PLANES || hint->planes[0].width == 0 ||
        hint->planes[0].height == 0 || hint->layout != NVBUF_LAYOUT_PITCH)
        return -1;
    if (hint->memType == NVBUF_MEM_SYSTEM)
        return import_host(dmabuf_fd, hint, out);
    NvVaBackend *be = NULL;
    if (nv_va_backend_create(hint->gpuId, NULL, &be) != NV_VA_OK)
        return -1;
    NvVaSurfaceDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.width = hint->planes[0].width;
    desc.height = hint->planes[0].height;
    desc.format = nvbuf_to_va_format(hint->colorFormat);
    desc.plane_count = hint->num_planes;
    desc.external = true;
    uint64_t size = hint->totalSize;
    for (uint32_t i = 0; i < desc.plane_count; i++) {
        uint64_t psize = hint->planes[i].psize ? hint->planes[i].psize :
                         (uint64_t)hint->planes[i].pitch * hint->planes[i].height;
        uint64_t end = (uint64_t)hint->planes[i].offset + psize;
        if (end > UINT32_MAX || (hint->totalSize && end > hint->totalSize)) {
            nv_va_backend_destroy(be);
            return -1;
        }
        if (end > size)
            size = end;
        desc.planes[i].dmabuf_fd = -1;
        desc.planes[i].offset = hint->planes[i].offset;
        desc.planes[i].pitch = hint->planes[i].pitch;
    }
    for (uint32_t i = 0; i < desc.plane_count; i++)
        desc.planes[i].size = size;
    NvVaSurface *va = NULL;
    if (nv_va_surface_from_dmabuf(be, dmabuf_fd, &desc, &va) != NV_VA_OK) {
        nv_va_backend_destroy(be);
        return -1;
    }
    NvBufBatch *b = calloc(1, sizeof(*b));
    if (!b) {
        nv_va_surface_unref(va);
        nv_va_backend_destroy(be);
        return -1;
    }
    b->nitem = 1;
    b->items = calloc(1, sizeof(NvBufItem));
    b->pub.surfaceList = calloc(1, sizeof(NvBufSurfaceParams));
    if (!b->items || !b->pub.surfaceList) {
        free(b->items);
        free(b->pub.surfaceList);
        free(b);
        nv_va_surface_unref(va);
        nv_va_backend_destroy(be);
        return -1;
    }
    b->va_backend = be;
    b->items[0].va = va;
    b->pub.gpuId = hint->gpuId;
    b->pub.batchSize = 1;
    b->pub.numFilled = 1;
    b->pub.memType = NVBUF_MEM_CUDA_DEVICE;
    b->pub.isImportedBuf = true;
    NvBufSurfaceParams *sp = &b->pub.surfaceList[0];
    memset(sp, 0, sizeof(*sp));
    sp->width = hint->planes[0].width;
    sp->height = hint->planes[0].height;
    sp->pitch = hint->planes[0].pitch;
    sp->colorFormat = hint->colorFormat;
    sp->layout = NVBUF_LAYOUT_PITCH;
    NvVaSurfaceDesc owned_desc;
    if (nv_va_surface_desc(va, &owned_desc) != NV_VA_OK) {
        NvBufSurfaceDestroy(&b->pub);
        return -1;
    }
    sp->bufferDesc = (uint64_t)owned_desc.planes[0].dmabuf_fd;
    sp->dataSize = (uint32_t)size;
    sp->planeParams.num_planes = desc.plane_count;
    for (uint32_t i = 0; i < desc.plane_count; i++) {
        sp->planeParams.width[i] = hint->planes[i].width;
        sp->planeParams.height[i] = hint->planes[i].height;
        sp->planeParams.pitch[i] = hint->planes[i].pitch;
        sp->planeParams.offset[i] = hint->planes[i].offset;
        sp->planeParams.psize[i] = hint->planes[i].psize ? hint->planes[i].psize :
                                    hint->planes[i].pitch * hint->planes[i].height;
        sp->planeParams.bytesPerPix[i] = 4;
        if (hint->colorFormat == NVBUF_COLOR_FORMAT_NV12)
            sp->planeParams.bytesPerPix[i] = (i == 0) ? 1 : 2;
    }
    if (wrap_add(dmabuf_fd, &b->pub) != 0) {
        NvBufSurfaceDestroy(&b->pub);
        return -1;
    }
    *out = &b->pub;
    return 0;
}

void nvbuf_fdmap_destroy(NvBufSurface *surf)
{
    if (!surf)
        return;
    wrap_del(surf);
    NvBufSurfaceDestroy(surf);
}

int nvbuf_fdmap_from_fd(int dmabuf_fd, NvBufSurface **out)
{
    if (dmabuf_fd < 0 || !out)
        return -1;
    *out = wrap_find(dmabuf_fd);
    return *out ? 0 : NvBufSurfaceFromFd(dmabuf_fd, (void **)out);
}

#endif /* MAINSTREAM_HAVE_VA */
