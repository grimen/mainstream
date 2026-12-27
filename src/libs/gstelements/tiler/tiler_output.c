/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "tiler_output.h"

#include "nvbufsurface_priv.h"

#include <string.h>

GstNvTilerPath gst_nv_tiler_select_path(guint compute_hw, gint nvbuf_memory_type,
                                        const NvBufSurface *in_s)
{
    /* VIC (2) has no hardware here and is the host blit. */
    if (!in_s || in_s->memType != NVBUF_MEM_CUDA_DEVICE || compute_hw == 2)
        return GST_NV_TILER_PATH_HOST;
    /* GPU (1) ignores nvbuf-memory-type and must not silently host-blit. */
    if (compute_hw == 1)
        return GST_NV_TILER_PATH_DEVICE_ONLY;
    /* Auto: default and cuda-device stay on the device; pinned, unified and
     * surface-array use the host blit (no Jetson allocator). */
    return nvbuf_memory_type == 0 || nvbuf_memory_type == 2 ? GST_NV_TILER_PATH_DEVICE
                                                            : GST_NV_TILER_PATH_HOST;
}

gboolean gst_nv_tiler_is_host_alias(NvBufSurface *s)
{
    return nvbuf_surface_host_alias_internal(s) != 0;
}

gboolean gst_nv_tiler_output_params(NvBufSurfaceColorFormat fmt, guint width, guint height,
                                    guint gpu_id, NvBufSurfaceCreateParams *out)
{
    if (!out || !width || !height ||
        (fmt != NVBUF_COLOR_FORMAT_NV12 && fmt != NVBUF_COLOR_FORMAT_RGBA))
        return FALSE;
    memset(out, 0, sizeof(*out));
    out->gpuId = gpu_id;
    out->width = width;
    out->height = height;
    out->colorFormat = fmt;
    out->layout = NVBUF_LAYOUT_PITCH;
    out->memType = NVBUF_MEM_CUDA_DEVICE;
    /* A non-contiguous CUDA_DEVICE surface is a VA image when VA is present.
     * Reading one back through its CPU mapping is an uncached read of video
     * memory, which made the host download of a 1080p RGBA frame take ~300 ms. */
    out->isContiguous = true;
    return TRUE;
}

static gboolean surface_matches(const NvBufSurface *s, const NvBufSurfaceCreateParams *p)
{
    const NvBufSurfaceParams *sp = s->surfaceList;
    return s->batchSize == 1 && s->memType == p->memType && s->gpuId == p->gpuId &&
           s->isContiguous == p->isContiguous && sp->width == p->width && sp->height == p->height &&
           sp->colorFormat == p->colorFormat;
}

static void pool_remove(GstNvTilerSurfacePool *pool, guint i)
{
    NvBufSurfaceDestroy(pool->slot[i]);
    pool->slot[i] = pool->slot[--pool->n];
    pool->slot[pool->n] = NULL;
}

NvBufSurface *gst_nv_tiler_pool_acquire(GstNvTilerSurfacePool *pool,
                                        const NvBufSurfaceCreateParams *p)
{
    NvBufSurfaceCreateParams params;
    NvBufSurface *s = NULL;
    if (!pool || !p)
        return NULL;
    for (guint i = 0; i < pool->n;) {
        s = pool->slot[i];
        /* Downstream holders release their references from other threads;
         * the count is only read atomically. */
        if (!nvbuf_surface_unique_internal(s)) {
            i++;
            continue;
        }
        if (!surface_matches(s, p)) {
            pool_remove(pool, i);
            continue;
        }
        if (nvbuf_surface_ref_internal(s) != 0)
            return NULL;
        return s;
    }
    params = *p;
    s = NULL;
    if (NvBufSurfaceCreate(&s, 1, &params) != 0)
        return NULL;
    if (pool->n < GST_NV_TILER_POOL_MAX && nvbuf_surface_ref_internal(s) == 0)
        pool->slot[pool->n++] = s;
    return s;
}

void gst_nv_tiler_pool_clear(GstNvTilerSurfacePool *pool)
{
    if (!pool)
        return;
    while (pool->n)
        pool_remove(pool, pool->n - 1);
}
