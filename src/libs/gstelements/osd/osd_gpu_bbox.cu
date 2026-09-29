/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Rectangles use half-open bounds and a border measured in pixels. */
#include "osd_gpu_bbox.h"

#include <math.h>

__device__ static void blend(unsigned char *px, unsigned r, unsigned g, unsigned b, float alpha)
{
    unsigned a = (unsigned)(fminf(1.0f, fmaxf(0.0f, alpha)) * 255.0f + 0.5f);
    if (!a)
        return;
    if (a == 255) {
        px[0] = (unsigned char)r;
        px[1] = (unsigned char)g;
        px[2] = (unsigned char)b;
        px[3] = 255;
        return;
    }
    px[0] = (unsigned char)(((unsigned)px[0] * (255 - a) + r * a) / 255);
    px[1] = (unsigned char)(((unsigned)px[1] * (255 - a) + g * a) / 255);
    px[2] = (unsigned char)(((unsigned)px[2] * (255 - a) + b * a) / 255);
    px[3] = (unsigned char)(((unsigned)px[3] * (255 - a) + 255 * a) / 255);
}

__global__ static void draw_bbox(unsigned char *dev, int w, int h, int pitch, OsdGpuRect r)
{
    int x = blockIdx.x * blockDim.x + threadIdx.x;
    int y = blockIdx.y * blockDim.y + threadIdx.y;
    if (x >= w || y >= h || r.x0 >= r.x1 || r.y0 >= r.y1)
        return;

    bool inside;
    bool border;
    if (fabsf(r.rotation_angle) > 0.001f) {
        float angle = r.rotation_angle * 0.017453292519943295f;
        float c = cosf(angle), s = sinf(angle);
        float cx = ((float)r.x0 + (float)r.x1) * 0.5f;
        float cy = ((float)r.y0 + (float)r.y1) * 0.5f;
        float dx = (x + 0.5f) - cx, dy = (y + 0.5f) - cy;
        float lx = c * dx + s * dy;
        float ly = -s * dx + c * dy;
        float half_w = (r.x1 - r.x0) * 0.5f;
        float half_h = (r.y1 - r.y0) * 0.5f;
        inside = lx >= -half_w && lx < half_w && ly >= -half_h && ly < half_h;
        border = inside && r.border_width > 0 &&
                 (lx < -half_w + r.border_width || lx >= half_w - r.border_width ||
                  ly < -half_h + r.border_width || ly >= half_h - r.border_width);
    }
    else {
        int x0 = r.x0 < 0 ? 0 : r.x0;
        int y0 = r.y0 < 0 ? 0 : r.y0;
        int x1 = r.x1 > w ? w : r.x1;
        int y1 = r.y1 > h ? h : r.y1;
        inside = x >= x0 && x < x1 && y >= y0 && y < y1;
        border = inside && r.border_width > 0 &&
                 ((unsigned)(x - x0) < r.border_width || (unsigned)(x1 - 1 - x) < r.border_width ||
                  (unsigned)(y - y0) < r.border_width || (unsigned)(y1 - 1 - y) < r.border_width);
    }
    if (!inside)
        return;
    unsigned char *px = dev + (size_t)y * (size_t)pitch + (size_t)x * 4;
    if (r.has_fill)
        blend(px, r.fr, r.fg, r.fb, r.fa);
    if (border)
        blend(px, r.r, r.g, r.b, r.a);
}

hipError_t osd_gpu_draw_bbox(unsigned char *dev, int w, int h, int pitch, const OsdGpuRect *rect,
                             hipStream_t stream)
{
    dim3 block(16, 16);
    dim3 grid((unsigned)(w + 15) / 16, (unsigned)(h + 15) / 16);
    draw_bbox<<<grid, block, 0, stream>>>(dev, w, h, pitch, *rect);
    return hipGetLastError();
}
