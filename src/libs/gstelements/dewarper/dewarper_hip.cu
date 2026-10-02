/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP bilinear remap. Inverse map from dewarper_proj.h (clean-room).
 */
#include "dewarper_hip.h"

#include <hip/hip_runtime.h>
#include <string.h>

#ifdef MAINSTREAM_HAVE_VA
#ifdef __cplusplus
extern "C" {
#endif
#include "nvbufsurface_priv.h"
#ifdef __cplusplus
}
#endif
#endif

static guint64 g_hits;

extern "C" guint64 gst_nv_dewarper_hip_hits(void)
{
    return g_hits;
}

extern "C" gboolean gst_nv_dewarper_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return FALSE;
    return TRUE;
}

extern "C" gboolean gst_nv_dewarper_hip_bind(guint gpu_id)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0 || (int)gpu_id >= n)
        return FALSE;
    return hipSetDevice((int)gpu_id) == hipSuccess;
}

__global__ void dewarp_kernel(const uint8_t *src, uint8_t *dst, DewarpJob job)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= job.dst_w || y >= job.dst_h)
        return;
    dewarp_pixel(src, dst + y * job.dst_pitch + x * 4, &job, x, y);
}

__global__ void scale_kernel(const uint8_t *src, int sw, int sh, int spitch, uint8_t *dst, int dw,
                             int dh, int dpitch, int address_mode)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dw || y >= dh)
        return;
    float sx = ((float)x + 0.5f) * (float)sw / (float)dw - 0.5f;
    float sy = ((float)y + 0.5f) * (float)sh / (float)dh - 0.5f;
    dewarp_bilinear(src, spitch, sw, sh, sx, sy, address_mode, dst + y * dpitch + x * 4);
}

static gboolean hip_acquire_plane(NvBufSurface *surf, guint idx, void **p0)
{
    NvBufSurfaceParams *sp;
    uint8_t *base;
    if (p0)
        *p0 = NULL;
    if (!surf || !surf->surfaceList || idx >= surf->batchSize || !p0)
        return FALSE;
    sp = &surf->surfaceList[idx];
#ifdef MAINSTREAM_HAVE_VA
    {
        NvBufBatch *b = nvbuf_batch_from_pub(surf);
        if (b && idx < b->nitem && b->items[idx].va) {
            if (nv_va_surface_hip_acquire(b->items[idx].va, p0, 0) != NV_VA_OK || !*p0)
                return FALSE;
            return TRUE;
        }
    }
#endif
    base = NULL;
    if (NvBufSurfaceMapCudaBuffer(surf, (int)idx) == 0)
        base = (uint8_t *)sp->mappedAddr.cudaPtr;
    if (!base)
        base = (uint8_t *)sp->dataPtr;
    if (!base)
        return FALSE;
    *p0 = base + sp->planeParams.offset[0];
    return TRUE;
}

extern "C" gboolean gst_nv_dewarper_hip_remap(NvBufSurface *src, guint src_idx, NvBufSurface *dst,
                                              guint dst_idx, const DewarpJob *job)
{
    void *s0 = NULL, *d0 = NULL;
    DewarpJob j;
    dim3 block(16, 16);
    dim3 grid;
    if (!src || !dst || !job || src->memType != NVBUF_MEM_CUDA_DEVICE ||
        dst->memType != NVBUF_MEM_CUDA_DEVICE || src_idx >= src->batchSize ||
        dst_idx >= dst->batchSize)
        return FALSE;
    if (!hip_acquire_plane(src, src_idx, &s0) || !hip_acquire_plane(dst, dst_idx, &d0))
        return FALSE;
    j = *job;
    j.src_pitch = (int)src->surfaceList[src_idx].planeParams.pitch[0];
    j.dst_pitch = (int)dst->surfaceList[dst_idx].planeParams.pitch[0];
    j.src_w = (int)src->surfaceList[src_idx].width;
    j.src_h = (int)src->surfaceList[src_idx].height;
    j.dst_w = (int)dst->surfaceList[dst_idx].width;
    j.dst_h = (int)dst->surfaceList[dst_idx].height;
    grid = dim3((unsigned)((j.dst_w + 15) / 16), (unsigned)((j.dst_h + 15) / 16));
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    hipLaunchKernelGGL(dewarp_kernel, grid, block, 0, 0, (const uint8_t *)s0, (uint8_t *)d0, j);
    if (hipGetLastError() != hipSuccess)
        return FALSE;
    if (hipDeviceSynchronize() != hipSuccess)
        return FALSE;
    g_hits++;
    return TRUE;
}

extern "C" gboolean gst_nv_dewarper_hip_scale(NvBufSurface *src, guint src_idx, NvBufSurface *dst,
                                              guint dst_idx)
{
    void *s0 = NULL, *d0 = NULL;
    NvBufSurfaceParams *ss, *ds;
    dim3 block(16, 16);
    dim3 grid;
    int sw, sh, dw, dh, sp, dp;
    if (!src || !dst || src->memType != NVBUF_MEM_CUDA_DEVICE ||
        dst->memType != NVBUF_MEM_CUDA_DEVICE || src_idx >= src->batchSize ||
        dst_idx >= dst->batchSize)
        return FALSE;
    if (!hip_acquire_plane(src, src_idx, &s0) || !hip_acquire_plane(dst, dst_idx, &d0))
        return FALSE;
    ss = &src->surfaceList[src_idx];
    ds = &dst->surfaceList[dst_idx];
    sw = (int)ss->width;
    sh = (int)ss->height;
    dw = (int)ds->width;
    dh = (int)ds->height;
    sp = (int)ss->planeParams.pitch[0];
    dp = (int)ds->planeParams.pitch[0];
    grid = dim3((unsigned)((dw + 15) / 16), (unsigned)((dh + 15) / 16));
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    hipLaunchKernelGGL(scale_kernel, grid, block, 0, 0, (const uint8_t *)s0, sw, sh, sp,
                       (uint8_t *)d0, dw, dh, dp, 0);
    if (hipGetLastError() != hipSuccess)
        return FALSE;
    if (hipDeviceSynchronize() != hipSuccess)
        return FALSE;
    return TRUE;
}
