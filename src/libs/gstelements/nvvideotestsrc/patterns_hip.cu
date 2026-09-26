/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP fill of CUDA_DEVICE NV12/RGBA NvBufSurface (SMPTE/snow/black + DS extras).
 */
#include "patterns.h"
#include "patterns_hip.h"

#include <hip/hip_runtime.h>
#include <limits.h>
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

extern "C" guint64 gst_nv_videotestsrc_hip_hits(void)
{
    return g_hits;
}

extern "C" gboolean gst_nv_videotestsrc_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return FALSE;
    return TRUE;
}

__device__ static unsigned char d_clamp(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (unsigned char)v;
}

__device__ static void d_rgb_to_yuv(unsigned char r, unsigned char g, unsigned char b,
                                    unsigned char *y, unsigned char *u, unsigned char *v)
{
    *y = d_clamp(((66 * r + 129 * g + 25 * b + 128) >> 8) + 16);
    *u = d_clamp(((-38 * r - 74 * g + 112 * b + 128) >> 8) + 128);
    *v = d_clamp(((112 * r - 94 * g - 18 * b + 128) >> 8) + 128);
}

__device__ static unsigned char d_snow(int x, int y, unsigned int frame)
{
    unsigned int s = (unsigned int)x * 374761393u + (unsigned int)y * 668265263u + frame * 362437u;
    s ^= s >> 13;
    s *= 1274126177u;
    return (unsigned char)(s >> 24);
}

__device__ static void d_pixel_rgb(int pattern, int x, int y, int w, int h, unsigned int frame,
                                   int hspeed, unsigned char *r, unsigned char *g, unsigned char *b)
{
    long long xx;
    int bar, i;
    float cx, cy, zx, zy, tmp, zoom;
    unsigned char s;
    switch (pattern) {
        case GST_NV_VIDEO_TEST_SRC_SMPTE:
            if (w <= 0) {
                *r = *g = *b = 0;
                return;
            }
            xx = ((long long)x + ((long long)frame * hspeed) % w) % w;
            if (xx < 0)
                xx += w;
            bar = (int)(xx * 7 / w);
            if (bar > 6)
                bar = 6;
            if (bar == 0) {
                *r = *g = *b = 192;
            }
            else if (bar == 1) {
                *r = 192;
                *g = 192;
                *b = 0;
            }
            else if (bar == 2) {
                *r = 0;
                *g = 192;
                *b = 192;
            }
            else if (bar == 3) {
                *r = 0;
                *g = 192;
                *b = 0;
            }
            else if (bar == 4) {
                *r = 192;
                *g = 0;
                *b = 192;
            }
            else if (bar == 5) {
                *r = 192;
                *g = 0;
                *b = 0;
            }
            else {
                *r = 0;
                *g = 0;
                *b = 192;
            }
            return;
        case GST_NV_VIDEO_TEST_SRC_SNOW:
            s = d_snow(x, y, frame);
            *r = *g = *b = s;
            return;
        case GST_NV_VIDEO_TEST_SRC_BLACK:
            *r = *g = *b = 0;
            return;
        case GST_NV_VIDEO_TEST_SRC_GRADIENT:
            *r = (unsigned char)(w > 1 ? x * 255 / (w - 1) : 0);
            *g = (unsigned char)(h > 1 ? y * 255 / (h - 1) : 0);
            *b = (unsigned char)((frame * 8) & 255);
            return;
        case GST_NV_VIDEO_TEST_SRC_MANDELBROT:
            zoom = 1.0f + 0.02f * (float)(frame % 50);
            cx = ((float)x / (float)(w > 0 ? w : 1) - 0.5f) * 3.0f / zoom - 0.7f;
            cy = ((float)y / (float)(h > 0 ? h : 1) - 0.5f) * 3.0f / zoom;
            zx = 0.0f;
            zy = 0.0f;
            for (i = 0; i < 32; i++) {
                tmp = zx * zx - zy * zy + cx;
                zy = 2.0f * zx * zy + cy;
                zx = tmp;
                if (zx * zx + zy * zy > 4.0f)
                    break;
            }
            *r = (unsigned char)(i * 7);
            *g = (unsigned char)(i * 13);
            *b = (unsigned char)(i * 21);
            return;
        default:
            *r = *g = *b = 0;
            return;
    }
}

__global__ void fill_rgba_kernel(unsigned char *dst, int pitch, int w, int h, int pattern,
                                 unsigned int frame, int hspeed)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    unsigned char r, g, b;
    unsigned char *p;
    if (x >= w || y >= h)
        return;
    d_pixel_rgb(pattern, x, y, w, h, frame, hspeed, &r, &g, &b);
    p = dst + y * pitch + x * 4;
    p[0] = r;
    p[1] = g;
    p[2] = b;
    p[3] = 255;
}

__global__ void fill_nv12_kernel(unsigned char *yp, int ypitch, unsigned char *uv, int uvpitch,
                                 int w, int h, int pattern, unsigned int frame, int hspeed)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    unsigned char r, g, b, Y, U, V;
    if (x >= w || y >= h)
        return;
    d_pixel_rgb(pattern, x, y, w, h, frame, hspeed, &r, &g, &b);
    d_rgb_to_yuv(r, g, b, &Y, &U, &V);
    yp[y * ypitch + x] = Y;
    if (uv && (x & 1) == 0 && (y & 1) == 0) {
        int uvx = x & ~1;
        uv[(y / 2) * uvpitch + uvx] = U;
        uv[(y / 2) * uvpitch + uvx + 1] = V;
    }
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
            if (sp->planeParams.num_planes > 1 &&
                (!p1 || nv_va_surface_hip_acquire(va, p1, 1) != NV_VA_OK || !*p1))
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
    if (sp->planeParams.num_planes > 1 && p1)
        *p1 = base + sp->planeParams.offset[1];
    return TRUE;
}

extern "C" gboolean gst_nv_videotestsrc_hip_fill(NvBufSurface *surf, guint idx, gint pattern,
                                                 guint frame, gint hspeed)
{
    NvBufSurfaceParams *sp;
    void *p0 = NULL, *p1 = NULL;
    int w, h;
    int previous;
    gboolean filled = FALSE;
    dim3 block(16, 16);
    dim3 grid;

    if (!surf || surf->memType != NVBUF_MEM_CUDA_DEVICE || idx >= surf->batchSize ||
        surf->gpuId > INT_MAX || hipGetDevice(&previous) != hipSuccess)
        return FALSE;
    if (previous != (int)surf->gpuId && hipSetDevice((int)surf->gpuId) != hipSuccess)
        return FALSE;
    if (!hip_acquire_planes(surf, idx, &p0, &p1) || !p0)
        goto restore_device;
    sp = &surf->surfaceList[idx];
    w = (int)sp->planeParams.width[0];
    h = (int)sp->planeParams.height[0];
    if (w <= 0 || h <= 0 ||
        (sp->planeParams.num_planes > 1 && !p1))
        goto restore_device;
    grid = dim3((unsigned)((w + 15) / 16), (unsigned)((h + 15) / 16));
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    if (sp->colorFormat == NVBUF_COLOR_FORMAT_RGBA) {
        hipLaunchKernelGGL(fill_rgba_kernel, grid, block, 0, 0, (unsigned char *)p0,
                           (int)sp->planeParams.pitch[0], w, h, pattern, frame, hspeed);
    }
    else if (sp->colorFormat == NVBUF_COLOR_FORMAT_NV12 ||
             sp->colorFormat == NVBUF_COLOR_FORMAT_NV12_ER ||
             sp->colorFormat == NVBUF_COLOR_FORMAT_NV12_709 ||
             sp->colorFormat == NVBUF_COLOR_FORMAT_NV12_709_ER) {
        hipLaunchKernelGGL(fill_nv12_kernel, grid, block, 0, 0, (unsigned char *)p0,
                           (int)sp->planeParams.pitch[0], (unsigned char *)p1,
                           (int)sp->planeParams.pitch[1], w, h, pattern, frame, hspeed);
    }
    else {
        goto restore_device;
    }
    if (hipGetLastError() != hipSuccess)
        goto restore_device;
    if (hipDeviceSynchronize() != hipSuccess)
        goto restore_device;
    g_hits++;
    filled = TRUE;

restore_device:
    if (previous != (int)surf->gpuId && hipSetDevice(previous) != hipSuccess)
        return FALSE;
    return filled;
}
