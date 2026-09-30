/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP block-match optical flow on CUDA_DEVICE NvBufSurface (RGBA/NV12).
 * grid_px is 1, 2, or 4 (gst-nvof grid-size).
 */
#include "of_hip.h"
#include "of_cpu.h"

#include <hip/hip_runtime.h>
#include <string.h>

static guint64 g_hits;

extern "C" guint64 gst_nv_of_hip_hits(void)
{
    return g_hits;
}

extern "C" gboolean gst_nv_of_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return FALSE;
    return TRUE;
}

extern "C" void gst_nv_of_hip_free(uint8_t **prev_gray_dev)
{
    if (prev_gray_dev && *prev_gray_dev) {
        (void)hipFree(*prev_gray_dev);
        *prev_gray_dev = NULL;
    }
}

__global__ void of_rgba_gray_kernel(const uint8_t *rgba, int pitch, uint8_t *gray, int gp, int w,
                                    int h)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= w || y >= h)
        return;
    const uint8_t *p = rgba + y * pitch + x * 4;
    gray[y * gp + x] = (uint8_t)((77u * p[0] + 150u * p[1] + 29u * p[2]) >> 8);
}

__global__ void of_copy_gray_kernel(const uint8_t *src, int sp, uint8_t *dst, int dp, int w, int h)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= w || y >= h)
        return;
    dst[y * dp + x] = src[y * sp + x];
}

__device__ static int of_iabs(int v)
{
    return v < 0 ? -v : v;
}

__global__ void of_bm_kernel(const uint8_t *prev, const uint8_t *curr, int w, int h, int pitch,
                             int radius, NvOFFlowVector *mv, unsigned int *cost, unsigned cols,
                             unsigned rows, int grid_px)
{
    int gx = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int gy = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    int x0, y0, dx, dy, i, j;
    int best = 0x7fffffff;
    int bdx = 0, bdy = 0, bl1 = 0;
    unsigned idx;
    if (gx >= (int)cols || gy >= (int)rows || grid_px < 1)
        return;
    x0 = gx * grid_px;
    y0 = gy * grid_px;
    for (dy = -radius; dy <= radius; dy++) {
        for (dx = -radius; dx <= radius; dx++) {
            int sad = 0;
            int l1;
            for (j = 0; j < grid_px; j++) {
                for (i = 0; i < grid_px; i++) {
                    int cx = x0 + i, cy = y0 + j;
                    int px = cx - dx, py = cy - dy;
                    uint8_t c = 0, p = 0;
                    int d;
                    if (cx >= 0 && cy >= 0 && cx < w && cy < h)
                        c = curr[cy * pitch + cx];
                    if (px >= 0 && py >= 0 && px < w && py < h)
                        p = prev[py * pitch + px];
                    d = (int)c - (int)p;
                    sad += d < 0 ? -d : d;
                }
            }
            l1 = of_iabs(dx) + of_iabs(dy);
            if (sad < best || (sad == best && l1 < bl1)) {
                best = sad;
                bdx = dx;
                bdy = dy;
                bl1 = l1;
            }
        }
    }
    idx = (unsigned)gy * cols + (unsigned)gx;
    mv[idx].flowx = (short)(bdx * 32);
    mv[idx].flowy = (short)(bdy * 32);
    if (cost)
        cost[idx] = (unsigned int)best;
}

static uint8_t *plane0_dev(NvBufSurface *s, guint idx, int *pitch, int *sw, int *sh,
                           NvBufSurfaceColorFormat *fmt)
{
    NvBufSurfaceParams *sp;
    uint8_t *base;
    if (!s || !s->surfaceList || idx >= s->batchSize || s->memType != NVBUF_MEM_CUDA_DEVICE)
        return NULL;
    sp = &s->surfaceList[idx];
    *pitch = (int)sp->planeParams.pitch[0];
    *sw = (int)sp->planeParams.width[0];
    *sh = (int)sp->planeParams.height[0];
    if (fmt)
        *fmt = sp->colorFormat;
    base = NULL;
    if (NvBufSurfaceMapCudaBuffer(s, (int)idx) == 0)
        base = (uint8_t *)sp->mappedAddr.cudaPtr;
    if (!base)
        base = (uint8_t *)sp->dataPtr;
    if (!base)
        return NULL;
    return base + sp->planeParams.offset[0];
}

static int bm_radius(int preset)
{
    if (preset >= 2)
        return 24;
    if (preset == 1)
        return 16;
    return 12;
}

extern "C" gboolean gst_nv_of_hip_flow(NvBufSurface *surf, guint idx, guint gpu_id, int preset,
                                       uint8_t **prev_gray_dev, int *pw, int *ph,
                                       NvOFFlowVector *mv, unsigned int *cost, unsigned rows,
                                       unsigned cols, int grid_px)
{
    uint8_t *src = NULL, *gray = NULL;
    int pitch = 0, sw = 0, sh = 0, gp;
    NvBufSurfaceColorFormat fmt = NVBUF_COLOR_FORMAT_RGBA;
    size_t gbytes, ncell;
    dim3 block(16, 16);
    dim3 grid;
    int radius;
    NvOFFlowVector *mv_dev = NULL;
    unsigned int *cost_dev = NULL;
    if (!surf || !prev_gray_dev || !pw || !ph || !mv || rows == 0 || cols == 0)
        return FALSE;
    if (grid_px < 1)
        grid_px = OF_GRID_PX;
    if (hipSetDevice((int)gpu_id) != hipSuccess)
        return FALSE;
    src = plane0_dev(surf, idx, &pitch, &sw, &sh, &fmt);
    if (!src || sw <= 0 || sh <= 0 || pitch <= 0)
        return FALSE;
    gp = sw;
    gbytes = (size_t)gp * (size_t)sh;
    ncell = (size_t)rows * (size_t)cols;
    if (*prev_gray_dev && (*pw != sw || *ph != sh)) {
        gst_nv_of_hip_free(prev_gray_dev);
        *pw = 0;
        *ph = 0;
    }
    if (hipMalloc(&gray, gbytes) != hipSuccess || !gray)
        return FALSE;
    grid.x = (unsigned)((sw + 15) / 16);
    grid.y = (unsigned)((sh + 15) / 16);
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    if (fmt == NVBUF_COLOR_FORMAT_NV12)
        hipLaunchKernelGGL(of_copy_gray_kernel, grid, block, 0, 0, src, pitch, gray, gp, sw, sh);
    else
        hipLaunchKernelGGL(of_rgba_gray_kernel, grid, block, 0, 0, src, pitch, gray, gp, sw, sh);
    if (hipGetLastError() != hipSuccess) {
        (void)hipFree(gray);
        return FALSE;
    }
    if (!*prev_gray_dev) {
        memset(mv, 0, ncell * sizeof(*mv));
        if (cost)
            memset(cost, 0, ncell * sizeof(*cost));
        *prev_gray_dev = gray;
        *pw = sw;
        *ph = sh;
        g_hits++;
        return TRUE;
    }
    radius = bm_radius(preset);
    if (hipMalloc(&mv_dev, ncell * sizeof(*mv_dev)) != hipSuccess || !mv_dev) {
        (void)hipFree(gray);
        return FALSE;
    }
    if (cost) {
        if (hipMalloc(&cost_dev, ncell * sizeof(*cost_dev)) != hipSuccess || !cost_dev) {
            (void)hipFree(mv_dev);
            (void)hipFree(gray);
            return FALSE;
        }
    }
    {
        dim3 b2(16, 16);
        dim3 g2((cols + 15) / 16, (rows + 15) / 16);
        if (g2.x == 0)
            g2.x = 1;
        if (g2.y == 0)
            g2.y = 1;
        hipLaunchKernelGGL(of_bm_kernel, g2, b2, 0, 0, *prev_gray_dev, gray, sw, sh, gp, radius,
                           mv_dev, cost_dev, cols, rows, grid_px);
    }
    if (hipGetLastError() != hipSuccess) {
        (void)hipFree(cost_dev);
        (void)hipFree(mv_dev);
        (void)hipFree(gray);
        return FALSE;
    }
    if (hipMemcpy(mv, mv_dev, ncell * sizeof(*mv), hipMemcpyDeviceToHost) != hipSuccess) {
        (void)hipFree(cost_dev);
        (void)hipFree(mv_dev);
        (void)hipFree(gray);
        return FALSE;
    }
    if (cost && cost_dev) {
        if (hipMemcpy(cost, cost_dev, ncell * sizeof(*cost), hipMemcpyDeviceToHost) != hipSuccess) {
            (void)hipFree(cost_dev);
            (void)hipFree(mv_dev);
            (void)hipFree(gray);
            return FALSE;
        }
    }
    (void)hipFree(cost_dev);
    (void)hipFree(mv_dev);
    gst_nv_of_hip_free(prev_gray_dev);
    *prev_gray_dev = gray;
    *pw = sw;
    *ph = sh;
    g_hits++;
    return TRUE;
}
