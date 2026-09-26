/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVBUF_FDMAP_H
#define NVBUF_FDMAP_H

#include "nvbufsurface.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Wrap an external DMABUF fd as NvBufSurface (decoder / cross-process import).
 * hint supplies width/height/format/pitches from NvBufSurfaceGetMapParams.
 * Destroy the result with nvbuf_fdmap_destroy so its lookup entry is removed.
 */
int nvbuf_fdmap_import(int dmabuf_fd, const NvBufSurfaceMapParams *hint, NvBufSurface **out);

/* Lookup: fdmap registry first, then NvBufSurfaceFromFd (Create'd live batches). */
int nvbuf_fdmap_from_fd(int dmabuf_fd, NvBufSurface **out);

void nvbuf_fdmap_destroy(NvBufSurface *surf);

#ifdef __cplusplus
}
#endif
#endif
