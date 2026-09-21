/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HIP class-map overlay onto a CUDA_DEVICE RGBA surface. The class map is
 * uploaded (small); the frame stays device-resident.
 */
#include "segvisual_hip.h"

#include <hip/hip_runtime.h>
#include <string.h>

static guint64 g_d2d;

extern "C" guint64 gst_nv_segvisual_hip_d2d_count(void)
{
    return g_d2d;
}

extern "C" gboolean gst_nv_segvisual_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return FALSE;
    return TRUE;
}

__device__ void class_rgb(int cls, uint8_t *r, uint8_t *g, uint8_t *b)
{
    const uint8_t pal[8][3] = {
        {0, 0, 0},     {255, 0, 0},   {0, 255, 0},   {0, 0, 255},
        {255, 255, 0}, {255, 0, 255}, {0, 255, 255}, {255, 128, 0},
    };
    unsigned i;
    if (cls <= 0) {
        *r = *g = *b = 0;
        return;
    }
    i = 1u + (unsigned)(cls - 1) % 7u;
    *r = pal[i][0];
    *g = pal[i][1];
    *b = pal[i][2];
}

__global__ void overlay_class_kernel(uint8_t *rgba, int pitch, int w, int h, const int *cmap,
                                     unsigned mw, unsigned mh, uint8_t alpha)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    unsigned mx, my;
    int cls;
    uint8_t cr, cg, cb, ia;
    uint8_t *px;
    if (x >= w || y >= h || !cmap || mw == 0 || mh == 0)
        return;
    mx = (unsigned)x * mw / (unsigned)w;
    my = (unsigned)y * mh / (unsigned)h;
    if (mx >= mw)
        mx = mw - 1;
    if (my >= mh)
        my = mh - 1;
    cls = cmap[my * mw + mx];
    if (cls <= 0)
        return;
    class_rgb(cls, &cr, &cg, &cb);
    ia = (uint8_t)(255 - alpha);
    px = rgba + y * pitch + x * 4;
    px[0] = (uint8_t)(((unsigned)px[0] * ia + (unsigned)cr * alpha) / 255u);
    px[1] = (uint8_t)(((unsigned)px[1] * ia + (unsigned)cg * alpha) / 255u);
    px[2] = (uint8_t)(((unsigned)px[2] * ia + (unsigned)cb * alpha) / 255u);
}

static uint8_t *rgba_dev(NvBufSurface *s, int *pitch, int *w, int *h)
{
    NvBufSurfaceParams *sp;
    uint8_t *base;
    if (!s || !s->surfaceList || s->memType != NVBUF_MEM_CUDA_DEVICE)
        return NULL;
    sp = &s->surfaceList[0];
    if (sp->colorFormat != NVBUF_COLOR_FORMAT_RGBA)
        return NULL;
    *pitch = (int)sp->planeParams.pitch[0];
    *w = (int)sp->planeParams.width[0];
    *h = (int)sp->planeParams.height[0];
    base = NULL;
    if (NvBufSurfaceMapCudaBuffer(s, 0) == 0)
        base = (uint8_t *)sp->mappedAddr.cudaPtr;
    if (!base)
        base = (uint8_t *)sp->dataPtr;
    if (!base)
        return NULL;
    return base + sp->planeParams.offset[0];
}

extern "C" gboolean gst_nv_segvisual_hip_overlay(NvBufSurface *surf, const gint *class_map,
                                                 guint mw, guint mh, guint8 alpha)
{
    uint8_t *d = NULL;
    int *dmap = NULL;
    int pitch = 0, w = 0, h = 0;
    size_t nbytes;
    dim3 block(16, 16);
    dim3 grid;
    if (!surf || !class_map || mw == 0 || mh == 0)
        return FALSE;
    d = rgba_dev(surf, &pitch, &w, &h);
    if (!d || w <= 0 || h <= 0 || pitch < w * 4)
        return FALSE;
    nbytes = (size_t)mw * (size_t)mh * sizeof(int);
    if (hipMalloc(&dmap, nbytes) != hipSuccess || !dmap)
        return FALSE;
    if (hipMemcpy(dmap, class_map, nbytes, hipMemcpyHostToDevice) != hipSuccess) {
        (void)hipFree(dmap);
        return FALSE;
    }
    grid.x = (unsigned)((w + 15) / 16);
    grid.y = (unsigned)((h + 15) / 16);
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;
    hipLaunchKernelGGL(overlay_class_kernel, grid, block, 0, 0, d, pitch, w, h, dmap, mw, mh,
                       alpha);
    if (hipGetLastError() != hipSuccess || hipDeviceSynchronize() != hipSuccess) {
        (void)hipFree(dmap);
        return FALSE;
    }
    (void)hipFree(dmap);
    g_d2d++;
    return TRUE;
}
