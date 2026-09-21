/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP tile compositor: D2D nearest-neighbor scale of a CUDA_DEVICE batch
 * slot into a destination tile rectangle. Dest is never host-mapped for
 * the compose itself.
 */
#include "tiler_hip.h"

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

static guint64 g_h2d;
static guint64 g_d2d;

extern "C" guint64 gst_nv_tiler_hip_h2d_count(void)
{
    return g_h2d;
}

extern "C" guint64 gst_nv_tiler_hip_d2d_count(void)
{
    return g_d2d;
}

extern "C" gboolean gst_nv_tiler_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return FALSE;
    return TRUE;
}

__global__ void tiler_nn_plane(const uint8_t *src, int spitch, int sw, int sh, uint8_t *dst,
                               int dpitch, int ox, int oy, int tw, int th, int bpp)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= tw || y >= th)
        return;
    int sx = (tw > 0) ? (x * sw / tw) : 0;
    int sy = (th > 0) ? (y * sh / th) : 0;
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= sw)
        sx = sw - 1;
    if (sy >= sh)
        sy = sh - 1;
    const uint8_t *s = src + sy * spitch + sx * bpp;
    uint8_t *d = dst + (oy + y) * dpitch + (ox + x) * bpp;
    for (int i = 0; i < bpp; i++)
        d[i] = s[i];
}

static gboolean launch_nn(const uint8_t *src, int spitch, int sw, int sh, uint8_t *dst, int dpitch,
                          int ox, int oy, int tw, int th, int bpp)
{
    if (!src || !dst || sw <= 0 || sh <= 0 || tw <= 0 || th <= 0 || bpp <= 0)
        return FALSE;
    dim3 block(16, 16);
    dim3 grid((unsigned)((tw + 15) / 16), (unsigned)((th + 15) / 16));
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    hipLaunchKernelGGL(tiler_nn_plane, grid, block, 0, 0, src, spitch, sw, sh, dst, dpitch, ox, oy,
                       tw, th, bpp);
    return hipGetLastError() == hipSuccess;
}

static gboolean hip_acquire_planes(NvBufSurface *surf, guint idx, void **p0, void **p1)
{
    NvBufSurfaceParams *sp;
    uint8_t *base;
    if (p0)
        *p0 = NULL;
    if (p1)
        *p1 = NULL;
    if (!surf || !surf->surfaceList || idx >= surf->batchSize || !p0)
        return FALSE;
    sp = &surf->surfaceList[idx];
#ifdef MAINSTREAM_HAVE_VA
    {
        NvBufBatch *b = nvbuf_batch_from_pub(surf);
        if (b && idx < b->nitem && b->items[idx].va) {
            NvVaSurface *va = b->items[idx].va;
            if (nv_va_surface_hip_acquire(va, p0, 0) != NV_VA_OK || !*p0)
                return FALSE;
            if (sp->planeParams.num_planes > 1 && p1)
                (void)nv_va_surface_hip_acquire(va, p1, 1);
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
    if (sp->planeParams.num_planes > 1 && p1)
        *p1 = base + sp->planeParams.offset[1];
    return TRUE;
}

extern "C" gboolean gst_nv_tiler_hip_clear(NvBufSurface *dst, guint dst_idx)
{
    NvBufSurfaceParams *ds;
    void *d0 = NULL, *d1 = NULL;
    if (!dst || dst->memType != NVBUF_MEM_CUDA_DEVICE || dst_idx >= dst->batchSize)
        return FALSE;
    if (!hip_acquire_planes(dst, dst_idx, &d0, &d1))
        return FALSE;
    ds = &dst->surfaceList[dst_idx];
    if (d0) {
        size_t n = (size_t)ds->planeParams.pitch[0] * (size_t)ds->planeParams.height[0];
        if (hipMemset(d0, 0, n) != hipSuccess)
            return FALSE;
    }
    if (d1 && ds->planeParams.num_planes > 1) {
        size_t n = (size_t)ds->planeParams.pitch[1] * (size_t)ds->planeParams.height[1];
        int fill = (ds->colorFormat == NVBUF_COLOR_FORMAT_NV12 ||
                    ds->colorFormat == NVBUF_COLOR_FORMAT_NV12_ER ||
                    ds->colorFormat == NVBUF_COLOR_FORMAT_NV12_709 ||
                    ds->colorFormat == NVBUF_COLOR_FORMAT_NV12_709_ER)
                       ? 128
                       : 0;
        if (hipMemset(d1, fill, n) != hipSuccess)
            return FALSE;
    }
    return hipDeviceSynchronize() == hipSuccess;
}

extern "C" gboolean gst_nv_tiler_hip_tile(NvBufSurface *src, guint src_idx, NvBufSurface *dst,
                                          guint dst_idx, gint ox, gint oy, gint tw, gint th)
{
    NvBufSurfaceParams *ss, *ds;
    void *s0 = NULL, *s1 = NULL;
    void *d0 = NULL, *d1 = NULL;
    guint n;
    gint dw, dh;
    if (!src || !dst || src->memType != NVBUF_MEM_CUDA_DEVICE ||
        dst->memType != NVBUF_MEM_CUDA_DEVICE || src_idx >= src->batchSize ||
        dst_idx >= dst->batchSize)
        return FALSE;
    if (!gst_nv_tiler_hip_available())
        return FALSE;
    ss = &src->surfaceList[src_idx];
    ds = &dst->surfaceList[dst_idx];
    if (ss->colorFormat != ds->colorFormat)
        return FALSE;
    dw = (gint)ds->width;
    dh = (gint)ds->height;
    if (ox < 0)
        ox = 0;
    if (oy < 0)
        oy = 0;
    if (ox + tw > dw)
        tw = dw - ox;
    if (oy + th > dh)
        th = dh - oy;
    if (tw <= 0 || th <= 0)
        return FALSE;
    if (!hip_acquire_planes(src, src_idx, &s0, &s1))
        return FALSE;
    if (!hip_acquire_planes(dst, dst_idx, &d0, &d1))
        return FALSE;
    n = ss->planeParams.num_planes < ds->planeParams.num_planes ? ss->planeParams.num_planes
                                                                : ds->planeParams.num_planes;
    void *sptrs[2] = {s0, s1};
    void *dptrs[2] = {d0, d1};
    for (guint p = 0; p < n; p++) {
        int bpp = (int)ss->planeParams.bytesPerPix[p];
        int sox = ox;
        int soy = oy;
        int stw = tw;
        int sth = th;
        if (bpp <= 0)
            bpp = 1;
        if (!sptrs[p] || !dptrs[p])
            return FALSE;
        if (p > 0) {
            sox = ox / 2;
            soy = oy / 2;
            stw = tw / 2;
            sth = th / 2;
            if (stw <= 0 || sth <= 0)
                continue;
        }
        if (!launch_nn((const uint8_t *)sptrs[p], (int)ss->planeParams.pitch[p],
                       (int)ss->planeParams.width[p], (int)ss->planeParams.height[p],
                       (uint8_t *)dptrs[p], (int)ds->planeParams.pitch[p], sox, soy, stw, sth, bpp))
            return FALSE;
        g_d2d++;
    }
    return hipDeviceSynchronize() == hipSuccess;
}
