/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP alpha blend of two CUDA_DEVICE RGBA surfaces into a host destination
 * (D2D kernel + D2H of the result). Inputs are never H2D'd.
 */
#include "blender_hip.h"

#include <atomic>
#include <hip/hip_runtime.h>
#include <limits.h>
#include <string.h>

static std::atomic<guint64> g_d2d{0};

extern "C" guint64 gst_nv_blender_hip_d2d_count(void)
{
    return g_d2d.load(std::memory_order_relaxed);
}

extern "C" gboolean gst_nv_blender_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return FALSE;
    return TRUE;
}

__global__ void blend_rgba_kernel(const uint8_t *a, int ap, const uint8_t *b, int bp, uint8_t *d,
                                  int dp, int w, int h, uint8_t alpha)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= w || y >= h)
        return;
    uint8_t ia = (uint8_t)(255 - alpha);
    const uint8_t *pa = a + y * ap + x * 4;
    const uint8_t *pb = b + y * bp + x * 4;
    uint8_t *pd = d + y * dp + x * 4;
    pd[0] = (uint8_t)(((unsigned)pa[0] * alpha + (unsigned)pb[0] * ia) / 255u);
    pd[1] = (uint8_t)(((unsigned)pa[1] * alpha + (unsigned)pb[1] * ia) / 255u);
    pd[2] = (uint8_t)(((unsigned)pa[2] * alpha + (unsigned)pb[2] * ia) / 255u);
    pd[3] = (uint8_t)(((unsigned)pa[3] * alpha + (unsigned)pb[3] * ia) / 255u);
}

static uint8_t *rgba_dev(NvBufSurface *s, guint idx, int *pitch, int *sw, int *sh, gboolean *mapped)
{
    NvBufSurfaceParams *sp;
    uint8_t *base;
    if (!s || !s->surfaceList || idx >= s->batchSize || s->memType != NVBUF_MEM_CUDA_DEVICE)
        return NULL;
    sp = &s->surfaceList[idx];
    if (sp->colorFormat != NVBUF_COLOR_FORMAT_RGBA)
        return NULL;
    *pitch = (int)sp->planeParams.pitch[0];
    *sw = (int)sp->planeParams.width[0];
    *sh = (int)sp->planeParams.height[0];
    if (NvBufSurfaceMapCudaBuffer(s, (int)idx) != 0)
        return NULL;
    *mapped = TRUE;
    base = (uint8_t *)sp->mappedAddr.cudaPtr;
    if (!base)
        return NULL;
    return base + sp->planeParams.offset[0];
}

extern "C" gboolean gst_nv_blender_hip_blend(NvBufSurface *a, NvBufSurface *b, guint8 *dst_host,
                                             gint dst_pitch, gint w, gint h, guint8 alpha,
                                             guint gpu_id)
{
    uint8_t *da = NULL, *db = NULL, *dd = NULL;
    int ap = 0, bp = 0, aw = 0, ah = 0, bw = 0, bh = 0;
    int saved_device;
    gboolean ok = FALSE;
    gboolean mapped_a = FALSE, mapped_b = FALSE;
    size_t bytes;
    dim3 block(16, 16);
    dim3 grid;
    if (!a || !b || !dst_host || w <= 0 || w > INT_MAX / 4 || h <= 0 || dst_pitch < w * 4 ||
        gpu_id > INT_MAX || a->gpuId != gpu_id || b->gpuId != gpu_id ||
        hipGetDevice(&saved_device) != hipSuccess || hipSetDevice((int)gpu_id) != hipSuccess)
        return FALSE;
    da = rgba_dev(a, 0, &ap, &aw, &ah, &mapped_a);
    db = rgba_dev(b, 0, &bp, &bw, &bh, &mapped_b);
    if (!da || !db || ap < w * 4 || bp < w * 4 || aw < w || ah < h || bw < w || bh < h)
        goto done;
    bytes = (size_t)dst_pitch * (size_t)h;
    if (hipMalloc(&dd, bytes) != hipSuccess || !dd)
        goto done;
    grid.x = (unsigned)((w + 15) / 16);
    grid.y = (unsigned)((h + 15) / 16);
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    hipLaunchKernelGGL(blend_rgba_kernel, grid, block, 0, 0, da, ap, db, bp, dd, dst_pitch, w, h,
                       alpha);
    if (hipGetLastError() == hipSuccess &&
        hipMemcpy(dst_host, dd, bytes, hipMemcpyDeviceToHost) == hipSuccess)
        ok = TRUE;
done:
    if (dd)
        (void)hipFree(dd);
    if (mapped_b && NvBufSurfaceUnMapCudaBuffer(b, 0) != 0)
        ok = FALSE;
    if (mapped_a && NvBufSurfaceUnMapCudaBuffer(a, 0) != 0)
        ok = FALSE;
    if (hipSetDevice(saved_device) != hipSuccess)
        ok = FALSE;
    if (ok)
        g_d2d.fetch_add(1, std::memory_order_relaxed);
    return ok;
}
