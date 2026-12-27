/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVBUFSURFACE_PRIV_H
#define NVBUFSURFACE_PRIV_H

#include <stddef.h>
#include "nvbufsurface.h"

#ifdef MAINSTREAM_HAVE_VA
#include "nvbufsurface_va.h"
#endif

typedef struct NvBufItem {
    void *sys;
    size_t sys_size;
    bool borrowed; /* contiguous batch slices do not own the allocation */
    bool hip_allocated;
    bool hip_registered;
    bool device_only;
    bool imported_mmap;
    int imported_fd;
    void *cpu_shadow[NVBUF_MAX_PLANES];
    size_t cpu_shadow_cap[NVBUF_MAX_PLANES];
    uint32_t cpu_shadow_flags[NVBUF_MAX_PLANES];
    int cpu_mapped;
    uint32_t cpu_plane_refs[NVBUF_MAX_PLANES];
    int dev_mapped;
#ifdef MAINSTREAM_HAVE_VA
    NvVaSurface *va;
#endif
} NvBufItem;

typedef struct NvBufBatch {
    NvBufSurface pub; /* must be first — Destroy casts back */
    int (*owner_destroy)(NvBufSurface *);
    int (*owner_egl_map)(NvBufSurface *, int);
    int (*owner_egl_unmap)(NvBufSurface *, int);
    unsigned int refs; /* atomically accessed; layout shared with HIP C++ code */
    uint32_t nitem;
    bool host_alias; /* CUDA_* batch in host memory: MAINSTREAM_CPU_NVMM_ALIAS */
    NvBufItem *items;
#ifdef MAINSTREAM_HAVE_VA
    NvVaBackend *va_backend;
#endif
    struct NvBufBatch *next;
    struct NvBufBatch *prev; /* constant-time live-registry removal */
} NvBufBatch;

NvBufBatch *nvbuf_batch_from_pub(NvBufSurface *s);
int nvbuf_surface_ref_internal(NvBufSurface *s);
int nvbuf_surface_unique_internal(NvBufSurface *s);
/* Nonzero when a CUDA_* surface is host memory under MAINSTREAM_CPU_NVMM_ALIAS. */
int nvbuf_surface_host_alias_internal(NvBufSurface *s);
uint32_t nvbuf_surface_live_count(void);

int nvbuf_format_planes(NvBufSurfaceColorFormat fmt, uint32_t w, uint32_t h, uint32_t align,
                        NvBufSurfacePlaneParams *pp);

#ifdef MAINSTREAM_HAVE_VA
int nvbuf_va_available(void);
NvVaFormat nvbuf_to_va_format(NvBufSurfaceColorFormat fmt);
int nvbuf_va_backend_drm_fd(const NvVaBackend *b);
#else
static inline int nvbuf_va_available(void)
{
    return 0;
}
#endif

#ifdef MAINSTREAM_HAVE_EGL
int nvbuf_egl_map(NvBufSurface *surf, int index);
int nvbuf_egl_unmap(NvBufSurface *surf, int index);
#endif

#endif
