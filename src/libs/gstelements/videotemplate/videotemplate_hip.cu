/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "videotemplate_hip.h"

#include <hip/hip_runtime.h>
#include <string.h>

static guint64 g_hits;

extern "C" guint64 gst_nvdsvideotemplate_hip_hits(void)
{
    return g_hits;
}

extern "C" gboolean gst_nvdsvideotemplate_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess || n <= 0)
        return FALSE;
    return TRUE;
}

__global__ void fill_rgba_kernel(uint8_t *d, int pitch, int w, int h, uint8_t r, uint8_t g,
                                 uint8_t b, uint8_t a)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    uint8_t *p;
    if (x >= w || y >= h)
        return;
    p = d + y * pitch + x * 4;
    p[0] = r;
    p[1] = g;
    p[2] = b;
    p[3] = a;
}

static uint8_t *rgba_dev(NvBufSurface *s, guint idx, int *pitch, int *sw, int *sh)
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
    base = NULL;
    if (NvBufSurfaceMapCudaBuffer(s, (int)idx) == 0)
        base = (uint8_t *)sp->mappedAddr.cudaPtr;
    if (!base)
        base = (uint8_t *)sp->dataPtr;
    if (!base)
        return NULL;
    return base + sp->planeParams.offset[0];
}

extern "C" gboolean gst_nvdsvideotemplate_hip_fill(NvBufSurface *surf, guint gpu_id, guint8 r,
                                                   guint8 g, guint8 b, guint8 a)
{
    uint8_t *d = NULL;
    int pitch = 0, w = 0, h = 0;
    guint idx;
    dim3 block(16, 16);
    dim3 grid;

    if (!surf || !surf->numFilled || surf->numFilled > surf->batchSize)
        return FALSE;
    if (hipSetDevice((int)gpu_id) != hipSuccess)
        return FALSE;
    for (idx = 0; idx < surf->numFilled; idx++) {
        d = rgba_dev(surf, idx, &pitch, &w, &h);
        if (!d || pitch < w * 4 || w <= 0 || h <= 0)
            return FALSE;
        grid = dim3(((unsigned)w + 15u) / 16u, ((unsigned)h + 15u) / 16u);
        fill_rgba_kernel<<<grid, block>>>(d, pitch, w, h, r, g, b, a);
        if (hipGetLastError() != hipSuccess)
            return FALSE;
    }
    if (hipDeviceSynchronize() != hipSuccess)
        return FALSE;
    g_hits++;
    return TRUE;
}
