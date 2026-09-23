/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvbuf_fdmap — wrap external DMABUF as NvBufSurface (frozen FromFd/Import).
 */
#include "nvbuf_fdmap.h"

#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "../surface/nvbufsurface_priv.h"

static pthread_mutex_t g_mu __attribute__((unused)) = PTHREAD_MUTEX_INITIALIZER;
static NvBufBatch *g_wraps __attribute__((unused));

#ifndef MAINSTREAM_HAVE_VA
int nvbuf_fdmap_import(int dmabuf_fd, const NvBufSurfaceMapParams *hint, NvBufSurface **out)
{
    (void)dmabuf_fd;
    (void)hint;
    (void)out;
    return -1;
}
int nvbuf_fdmap_from_fd(int dmabuf_fd, NvBufSurface **out)
{
    return NvBufSurfaceFromFd(dmabuf_fd, (void **)out);
}
void nvbuf_fdmap_destroy(NvBufSurface *surf)
{
    NvBufSurfaceDestroy(surf);
}
#else

static void wrap_add(NvBufBatch *b)
{
    pthread_mutex_lock(&g_mu);
    b->next = g_wraps;
    g_wraps = b;
    pthread_mutex_unlock(&g_mu);
}

static void wrap_del(NvBufBatch *b)
{
    pthread_mutex_lock(&g_mu);
    NvBufBatch **pp = &g_wraps;
    while (*pp) {
        if (*pp == b) {
            *pp = b->next;
            break;
        }
        pp = &(*pp)->next;
    }
    pthread_mutex_unlock(&g_mu);
}

int nvbuf_fdmap_import(int dmabuf_fd, const NvBufSurfaceMapParams *hint, NvBufSurface **out)
{
    if (dmabuf_fd < 0 || !hint || !out || hint->planes[0].width == 0)
        return -1;
    NvVaBackend *be = NULL;
    if (nv_va_backend_create(hint->gpuId, NULL, &be) != NV_VA_OK)
        return -1;
    NvVaSurfaceDesc desc;
    memset(&desc, 0, sizeof(desc));
    desc.width = hint->planes[0].width;
    desc.height = hint->planes[0].height;
    desc.format = nvbuf_to_va_format(hint->colorFormat);
    desc.plane_count = hint->num_planes ? hint->num_planes : 1;
    desc.external = true;
    for (uint32_t i = 0; i < desc.plane_count && i < 4; i++) {
        desc.planes[i].dmabuf_fd = -1;
        desc.planes[i].offset = hint->planes[i].offset;
        desc.planes[i].pitch = hint->planes[i].pitch;
        desc.planes[i].size = hint->planes[i].psize;
    }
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
    NvBufSurfaceParams *sp = &b->pub.surfaceList[0];
    memset(sp, 0, sizeof(*sp));
    sp->width = hint->planes[0].width;
    sp->height = hint->planes[0].height;
    sp->pitch = hint->planes[0].pitch;
    sp->colorFormat = hint->colorFormat;
    sp->layout = NVBUF_LAYOUT_PITCH;
    sp->bufferDesc = (uint64_t)dmabuf_fd;
    sp->dataSize = hint->totalSize;
    sp->planeParams.num_planes = desc.plane_count;
    for (uint32_t i = 0; i < desc.plane_count; i++) {
        sp->planeParams.width[i] = hint->planes[i].width;
        sp->planeParams.height[i] = hint->planes[i].height;
        sp->planeParams.pitch[i] = hint->planes[i].pitch;
        sp->planeParams.offset[i] = hint->planes[i].offset;
        sp->planeParams.psize[i] = hint->planes[i].psize;
        sp->planeParams.bytesPerPix[i] = 4;
        if (hint->colorFormat == NVBUF_COLOR_FORMAT_NV12)
            sp->planeParams.bytesPerPix[i] = (i == 0) ? 1 : 2;
    }
    wrap_add(b);
    *out = &b->pub;
    return 0;
}

void nvbuf_fdmap_destroy(NvBufSurface *surf)
{
    if (!surf)
        return;
    wrap_del(nvbuf_batch_from_pub(surf));
    NvBufSurfaceDestroy(surf);
}

int nvbuf_fdmap_from_fd(int dmabuf_fd, NvBufSurface **out)
{
    if (dmabuf_fd < 0 || !out)
        return -1;
    pthread_mutex_lock(&g_mu);
    for (NvBufBatch *b = g_wraps; b; b = b->next) {
        if ((int)b->pub.surfaceList[0].bufferDesc == dmabuf_fd) {
            *out = &b->pub;
            pthread_mutex_unlock(&g_mu);
            return 0;
        }
    }
    pthread_mutex_unlock(&g_mu);
    return NvBufSurfaceFromFd(dmabuf_fd, (void **)out);
}

#endif /* MAINSTREAM_HAVE_VA */
