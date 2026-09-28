/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvbuf_fdmap — wrap external DMABUF as NvBufSurface (frozen FromFd/Import).
 */
#include "nvbuf_fdmap.h"

#include <pthread.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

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

int nvbuf_fdmap_import(int dmabuf_fd, const NvBufSurfaceMapParams *hint, NvBufSurface **out)
{
    NvBufSurfaceMapParams params;
    if (!out)
        return -1;
    *out = NULL;
    if (dmabuf_fd < 0 || !hint)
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

int nvbuf_fdmap_from_fd(int dmabuf_fd, NvBufSurface **out)
{
    if (dmabuf_fd < 0 || !out)
        return -1;
    *out = wrap_find(dmabuf_fd);
    return *out ? 0 : NvBufSurfaceFromFd(dmabuf_fd, (void **)out);
}

void nvbuf_fdmap_destroy(NvBufSurface *surf)
{
    if (!surf)
        return;
    wrap_del(surf);
    NvBufSurfaceDestroy(surf);
}
