/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "convert.h"

#include <hip/hip_runtime.h>
#include <string.h>

static __device__ inline uint8_t clampu8(int v)
{
    if (v < 0)
        return 0;
    if (v > 255)
        return 255;
    return (uint8_t)v;
}

/* Same geometry as host convert.c map_flip (DS 9.1 table). Dest size swaps for 90°. */
static __device__ void map_flip(int dx, int dy, int dw, int dh, int flip, int *sx, int *sy)
{
    switch (flip) {
        case 1: /* CCW 90 */
            *sx = dy;
            *sy = dw - 1 - dx;
            return;
        case 2: /* 180 */
            *sx = dw - 1 - dx;
            *sy = dh - 1 - dy;
            return;
        case 3: /* CW 90 */
            *sx = dh - 1 - dy;
            *sy = dx;
            return;
        case 4: /* horizontal */
            *sx = dw - 1 - dx;
            *sy = dy;
            return;
        case 5: /* upper-right / lower-left diagonal */
            *sx = dy;
            *sy = dx;
            return;
        case 6: /* vertical */
            *sx = dx;
            *sy = dh - 1 - dy;
            return;
        case 7: /* upper-left / lower-right diagonal */
            *sx = dh - 1 - dy;
            *sy = dw - 1 - dx;
            return;
        default:
            *sx = dx;
            *sy = dy;
            return;
    }
}

__global__ void conv_rgba_kernel(const uint8_t *src, int src_pitch, int src_w, int src_h,
                                 int crop_l, int crop_t, int crop_w, int crop_h, uint8_t *dst,
                                 int dst_pitch, int dst_w, int dst_h, int dst_l, int dst_t,
                                 int dst_cw, int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    uint8_t *px = dst + (dst_t + y) * dst_pitch + (dst_l + x) * 4;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (dst_cw > 0 ? dst_cw : 1);
        int sy = crop_t + (my * crop_h) / (dst_ch > 0 ? dst_ch : 1);
        if (sx < 0)
            sx = 0;
        if (sy < 0)
            sy = 0;
        if (sx >= src_w)
            sx = src_w - 1;
        if (sy >= src_h)
            sy = src_h - 1;
        const uint8_t *s = src + sy * src_pitch + sx * 4;
        px[0] = s[0];
        px[1] = s[1];
        px[2] = s[2];
        px[3] = s[3];
        return;
    }
    float fx = (float)crop_l +
               ((float)mx + 0.5f) * (float)crop_w / (float)(dst_cw > 0 ? dst_cw : 1) - 0.5f;
    float fy = (float)crop_t +
               ((float)my + 0.5f) * (float)crop_h / (float)(dst_ch > 0 ? dst_ch : 1) - 0.5f;
    int x0 = (int)fx, y0 = (int)fy;
    float tx = fx - (float)x0, ty = fy - (float)y0;
    int x1 = x0 + 1, y1 = y0 + 1;
    if (x0 < 0)
        x0 = 0;
    if (y0 < 0)
        y0 = 0;
    if (x1 < 0)
        x1 = 0;
    if (y1 < 0)
        y1 = 0;
    if (x0 >= src_w)
        x0 = src_w - 1;
    if (x1 >= src_w)
        x1 = src_w - 1;
    if (y0 >= src_h)
        y0 = src_h - 1;
    if (y1 >= src_h)
        y1 = src_h - 1;
    const uint8_t *s00 = src + y0 * src_pitch + x0 * 4;
    const uint8_t *s10 = src + y0 * src_pitch + x1 * 4;
    const uint8_t *s01 = src + y1 * src_pitch + x0 * 4;
    const uint8_t *s11 = src + y1 * src_pitch + x1 * 4;
    for (int c = 0; c < 4; c++)
        px[c] = clampu8((int)((1 - tx) * (1 - ty) * s00[c] + tx * (1 - ty) * s10[c] +
                              (1 - tx) * ty * s01[c] + tx * ty * s11[c]));
}

gboolean gst_nv_hip_available(void)
{
    int n = 0;
    if (hipGetDeviceCount(&n) != hipSuccess)
        return FALSE;
    return n > 0;
}

__device__ void sample_nv12(const uint8_t *ypl, const uint8_t *uvpl, int ypitch, int uvpitch,
                            int src_w, int src_h, int sx, int sy, uint8_t *r, uint8_t *g,
                            uint8_t *b)
{
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= src_w)
        sx = src_w - 1;
    if (sy >= src_h)
        sy = src_h - 1;
    int Y = ypl[sy * ypitch + sx];
    int uvx = sx & ~1;
    int U = uvpl[(sy / 2) * uvpitch + uvx];
    int V = uvpl[(sy / 2) * uvpitch + uvx + 1];
    int c = Y - 16;
    int d = U - 128;
    int e = V - 128;
    *r = clampu8((298 * c + 409 * e + 128) >> 8);
    *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clampu8((298 * c + 516 * d + 128) >> 8);
}

__global__ void conv_nv12_to_rgba_kernel(const uint8_t *ypl, const uint8_t *uvpl, int ypitch,
                                         int uvpitch, int src_w, int src_h, int crop_l, int crop_t,
                                         int crop_w, int crop_h, uint8_t *dst, int dst_pitch,
                                         int dst_l, int dst_t, int dst_cw, int dst_ch, int nearest,
                                         int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    uint8_t *px = dst + (dst_t + y) * dst_pitch + (dst_l + x) * 4;
    int mx, my, sx, sy;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    if (nearest) {
        sx = crop_l + (mx * crop_w) / (dst_cw > 0 ? dst_cw : 1);
        sy = crop_t + (my * crop_h) / (dst_ch > 0 ? dst_ch : 1);
    }
    else {
        float fx = (float)crop_l +
                   ((float)mx + 0.5f) * (float)crop_w / (float)(dst_cw > 0 ? dst_cw : 1) - 0.5f;
        float fy = (float)crop_t +
                   ((float)my + 0.5f) * (float)crop_h / (float)(dst_ch > 0 ? dst_ch : 1) - 0.5f;
        sx = (int)(fx + 0.5f);
        sy = (int)(fy + 0.5f);
    }
    uint8_t r, g, b;
    sample_nv12(ypl, uvpl, ypitch, uvpitch, src_w, src_h, sx, sy, &r, &g, &b);
    px[0] = r;
    px[1] = g;
    px[2] = b;
    px[3] = 255;
}

__device__ void sample_i420(const uint8_t *ypl, const uint8_t *upl, const uint8_t *vpl, int ypitch,
                            int upitch, int vpitch, int src_w, int src_h, int sx, int sy,
                            uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= src_w)
        sx = src_w - 1;
    if (sy >= src_h)
        sy = src_h - 1;
    int Y = ypl[sy * ypitch + sx];
    int U = upl[(sy / 2) * upitch + (sx / 2)];
    int V = vpl[(sy / 2) * vpitch + (sx / 2)];
    int c = Y - 16;
    int d = U - 128;
    int e = V - 128;
    *r = clampu8((298 * c + 409 * e + 128) >> 8);
    *g = clampu8((298 * c - 100 * d - 208 * e + 128) >> 8);
    *b = clampu8((298 * c + 516 * d + 128) >> 8);
}

__global__ void conv_i420_to_rgba_kernel(const uint8_t *ypl, const uint8_t *upl, const uint8_t *vpl,
                                         int ypitch, int upitch, int vpitch, int src_w, int src_h,
                                         int crop_l, int crop_t, int crop_w, int crop_h,
                                         uint8_t *dst, int dst_pitch, int dst_l, int dst_t,
                                         int dst_cw, int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    uint8_t *px = dst + (dst_t + y) * dst_pitch + (dst_l + x) * 4;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    uint8_t r, g, b;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (dst_cw > 0 ? dst_cw : 1);
        int sy = crop_t + (my * crop_h) / (dst_ch > 0 ? dst_ch : 1);
        sample_i420(ypl, upl, vpl, ypitch, upitch, vpitch, src_w, src_h, sx, sy, &r, &g, &b);
    }
    else {
        float fx = (float)crop_l +
                   ((float)mx + 0.5f) * (float)crop_w / (float)(dst_cw > 0 ? dst_cw : 1) - 0.5f;
        float fy = (float)crop_t +
                   ((float)my + 0.5f) * (float)crop_h / (float)(dst_ch > 0 ? dst_ch : 1) - 0.5f;
        int x0 = (int)fx, y0 = (int)fy;
        float tx = fx - (float)x0, ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
        sample_i420(ypl, upl, vpl, ypitch, upitch, vpitch, src_w, src_h, x0, y0, &r00, &g00, &b00);
        sample_i420(ypl, upl, vpl, ypitch, upitch, vpitch, src_w, src_h, x0 + 1, y0, &r10, &g10,
                    &b10);
        sample_i420(ypl, upl, vpl, ypitch, upitch, vpitch, src_w, src_h, x0, y0 + 1, &r01, &g01,
                    &b01);
        sample_i420(ypl, upl, vpl, ypitch, upitch, vpitch, src_w, src_h, x0 + 1, y0 + 1, &r11, &g11,
                    &b11);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
    }
    px[0] = r;
    px[1] = g;
    px[2] = b;
    px[3] = 255;
}

__global__ void conv_nv12_scale_kernel(const uint8_t *sypl, const uint8_t *suv, int syp, int suvp,
                                       int src_w, int src_h, int crop_l, int crop_t, int crop_w,
                                       int crop_h, uint8_t *dypl, uint8_t *duv, int dyp, int duvp,
                                       int dst_w, int dst_h, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_w || y >= dst_h)
        return;
    int mx, my;
    map_flip(x, y, dst_w, dst_h, flip, &mx, &my);
    int sx = crop_l + (mx * crop_w) / (dst_w > 0 ? dst_w : 1);
    int sy = crop_t + (my * crop_h) / (dst_h > 0 ? dst_h : 1);
    if (!nearest) {
        float fx = (float)crop_l +
                   ((float)mx + 0.5f) * (float)crop_w / (float)(dst_w > 0 ? dst_w : 1) - 0.5f;
        float fy = (float)crop_t +
                   ((float)my + 0.5f) * (float)crop_h / (float)(dst_h > 0 ? dst_h : 1) - 0.5f;
        sx = (int)(fx + 0.5f);
        sy = (int)(fy + 0.5f);
    }
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= src_w)
        sx = src_w - 1;
    if (sy >= src_h)
        sy = src_h - 1;
    dypl[y * dyp + x] = sypl[sy * syp + sx];
    if ((x & 1) == 0 && (y & 1) == 0) {
        int uvx = sx & ~1;
        duv[(y / 2) * duvp + x] = suv[(sy / 2) * suvp + uvx];
        duv[(y / 2) * duvp + x + 1] = suv[(sy / 2) * suvp + uvx + 1];
    }
}

__device__ void rgb_to_yuv(uint8_t r, uint8_t g, uint8_t b, uint8_t *y, uint8_t *u, uint8_t *v)
{
    *y = clampu8(((66 * (int)r + 129 * (int)g + 25 * (int)b + 128) >> 8) + 16);
    *u = clampu8(((-38 * (int)r - 74 * (int)g + 112 * (int)b + 128) >> 8) + 128);
    *v = clampu8(((112 * (int)r - 94 * (int)g - 18 * (int)b + 128) >> 8) + 128);
}

__device__ void sample_rgba(const uint8_t *src, int src_pitch, int src_w, int src_h, int sx, int sy,
                            uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= src_w)
        sx = src_w - 1;
    if (sy >= src_h)
        sy = src_h - 1;
    const uint8_t *s = src + sy * src_pitch + sx * 4;
    *r = s[0];
    *g = s[1];
    *b = s[2];
}

__global__ void conv_rgba_to_nv12_kernel(const uint8_t *src, int src_pitch, int src_w, int src_h,
                                         int crop_l, int crop_t, int crop_w, int crop_h,
                                         uint8_t *dypl, uint8_t *duv, int dyp, int duvp, int dst_l,
                                         int dst_t, int dst_cw, int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    uint8_t r, g, b;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (dst_cw > 0 ? dst_cw : 1);
        int sy = crop_t + (my * crop_h) / (dst_ch > 0 ? dst_ch : 1);
        sample_rgba(src, src_pitch, src_w, src_h, sx, sy, &r, &g, &b);
    }
    else {
        float fx = (float)crop_l +
                   ((float)mx + 0.5f) * (float)crop_w / (float)(dst_cw > 0 ? dst_cw : 1) - 0.5f;
        float fy = (float)crop_t +
                   ((float)my + 0.5f) * (float)crop_h / (float)(dst_ch > 0 ? dst_ch : 1) - 0.5f;
        int x0 = (int)fx, y0 = (int)fy;
        float tx = fx - (float)x0, ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
        sample_rgba(src, src_pitch, src_w, src_h, x0, y0, &r00, &g00, &b00);
        sample_rgba(src, src_pitch, src_w, src_h, x0 + 1, y0, &r10, &g10, &b10);
        sample_rgba(src, src_pitch, src_w, src_h, x0, y0 + 1, &r01, &g01, &b01);
        sample_rgba(src, src_pitch, src_w, src_h, x0 + 1, y0 + 1, &r11, &g11, &b11);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
    }
    uint8_t Y, U, V;
    rgb_to_yuv(r, g, b, &Y, &U, &V);
    dypl[dy * dyp + dx] = Y;
    if (((dx | dy) & 1) == 0) {
        duv[(dy / 2) * duvp + dx] = U;
        duv[(dy / 2) * duvp + dx + 1] = V;
    }
}

__global__ void conv_rgba_to_i420_kernel(const uint8_t *src, int src_pitch, int src_w, int src_h,
                                         int crop_l, int crop_t, int crop_w, int crop_h,
                                         uint8_t *dypl, uint8_t *dup, uint8_t *dvp, int dyp,
                                         int dupitch, int dvpitch, int dst_l, int dst_t, int dst_cw,
                                         int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    uint8_t r, g, b;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (dst_cw > 0 ? dst_cw : 1);
        int sy = crop_t + (my * crop_h) / (dst_ch > 0 ? dst_ch : 1);
        sample_rgba(src, src_pitch, src_w, src_h, sx, sy, &r, &g, &b);
    }
    else {
        float fx = (float)crop_l +
                   ((float)mx + 0.5f) * (float)crop_w / (float)(dst_cw > 0 ? dst_cw : 1) - 0.5f;
        float fy = (float)crop_t +
                   ((float)my + 0.5f) * (float)crop_h / (float)(dst_ch > 0 ? dst_ch : 1) - 0.5f;
        int x0 = (int)fx, y0 = (int)fy;
        float tx = fx - (float)x0, ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11;
        sample_rgba(src, src_pitch, src_w, src_h, x0, y0, &r00, &g00, &b00);
        sample_rgba(src, src_pitch, src_w, src_h, x0 + 1, y0, &r10, &g10, &b10);
        sample_rgba(src, src_pitch, src_w, src_h, x0, y0 + 1, &r01, &g01, &b01);
        sample_rgba(src, src_pitch, src_w, src_h, x0 + 1, y0 + 1, &r11, &g11, &b11);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
    }
    uint8_t Y, U, V;
    rgb_to_yuv(r, g, b, &Y, &U, &V);
    dypl[dy * dyp + dx] = Y;
    if (((dx | dy) & 1) == 0) {
        dup[(dy / 2) * dupitch + (dx / 2)] = U;
        dvp[(dy / 2) * dvpitch + (dx / 2)] = V;
    }
}

static __device__ void map_src_xy(int x, int y, int dst_cw, int dst_ch, int crop_l, int crop_t,
                                  int crop_w, int crop_h, int src_w, int src_h, int nearest,
                                  int flip, int *sx, int *sy)
{
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    int ssx = crop_l + (mx * crop_w) / (dst_cw > 0 ? dst_cw : 1);
    int ssy = crop_t + (my * crop_h) / (dst_ch > 0 ? dst_ch : 1);
    if (!nearest) {
        float fx = (float)crop_l +
                   ((float)mx + 0.5f) * (float)crop_w / (float)(dst_cw > 0 ? dst_cw : 1) - 0.5f;
        float fy = (float)crop_t +
                   ((float)my + 0.5f) * (float)crop_h / (float)(dst_ch > 0 ? dst_ch : 1) - 0.5f;
        ssx = (int)(fx + 0.5f);
        ssy = (int)(fy + 0.5f);
    }
    if (ssx < 0)
        ssx = 0;
    if (ssy < 0)
        ssy = 0;
    if (ssx >= src_w)
        ssx = src_w - 1;
    if (ssy >= src_h)
        ssy = src_h - 1;
    *sx = ssx;
    *sy = ssy;
}

__global__ void conv_i420_to_nv12_kernel(const uint8_t *sypl, const uint8_t *sup, const uint8_t *svp,
                                         int syp, int supitch, int svpitch, int src_w, int src_h,
                                         int crop_l, int crop_t, int crop_w, int crop_h,
                                         uint8_t *dypl, uint8_t *duv, int dyp, int duvp, int dst_l,
                                         int dst_t, int dst_cw, int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int sx, sy;
    map_src_xy(x, y, dst_cw, dst_ch, crop_l, crop_t, crop_w, crop_h, src_w, src_h, nearest, flip,
               &sx, &sy);
    dypl[dy * dyp + dx] = sypl[sy * syp + sx];
    if (((dx | dy) & 1) == 0) {
        duv[(dy / 2) * duvp + dx] = sup[(sy / 2) * supitch + (sx / 2)];
        duv[(dy / 2) * duvp + dx + 1] = svp[(sy / 2) * svpitch + (sx / 2)];
    }
}

__global__ void conv_nv12_to_i420_kernel(const uint8_t *sypl, const uint8_t *suv, int syp, int suvp,
                                         int src_w, int src_h, int crop_l, int crop_t, int crop_w,
                                         int crop_h, uint8_t *dypl, uint8_t *dup, uint8_t *dvp,
                                         int dyp, int dupitch, int dvpitch, int dst_l, int dst_t,
                                         int dst_cw, int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int sx, sy;
    map_src_xy(x, y, dst_cw, dst_ch, crop_l, crop_t, crop_w, crop_h, src_w, src_h, nearest, flip,
               &sx, &sy);
    dypl[dy * dyp + dx] = sypl[sy * syp + sx];
    if (((dx | dy) & 1) == 0) {
        int uvx = sx & ~1;
        dup[(dy / 2) * dupitch + (dx / 2)] = suv[(sy / 2) * suvp + uvx];
        dvp[(dy / 2) * dvpitch + (dx / 2)] = suv[(sy / 2) * suvp + uvx + 1];
    }
}

__global__ void conv_i420_scale_kernel(const uint8_t *sypl, const uint8_t *sup, const uint8_t *svp,
                                       int syp, int supitch, int svpitch, int src_w, int src_h,
                                       int crop_l, int crop_t, int crop_w, int crop_h,
                                       uint8_t *dypl, uint8_t *dup, uint8_t *dvp, int dyp,
                                       int dupitch, int dvpitch, int dst_l, int dst_t, int dst_cw,
                                       int dst_ch, int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int dx = dst_l + x;
    int dy = dst_t + y;
    int sx, sy;
    map_src_xy(x, y, dst_cw, dst_ch, crop_l, crop_t, crop_w, crop_h, src_w, src_h, nearest, flip,
               &sx, &sy);
    dypl[dy * dyp + dx] = sypl[sy * syp + sx];
    if (((dx | dy) & 1) == 0) {
        dup[(dy / 2) * dupitch + (dx / 2)] = sup[(sy / 2) * supitch + (sx / 2)];
        dvp[(dy / 2) * dvpitch + (dx / 2)] = svp[(sy / 2) * svpitch + (sx / 2)];
    }
}

/* Host convert.c packed layouts: RGBA, BGRx (B,G,R,x=255), RGB, BGR, GRAY8 (Y replicated). */
#define HIP_PK_RGBA 0
#define HIP_PK_BGRX 1
#define HIP_PK_RGB 2
#define HIP_PK_BGR 3
#define HIP_PK_GRAY 4

static int hip_pack_kind(GstVideoFormat f)
{
    switch (f) {
        case GST_VIDEO_FORMAT_RGBA:
            return HIP_PK_RGBA;
        case GST_VIDEO_FORMAT_BGRx:
            return HIP_PK_BGRX;
        case GST_VIDEO_FORMAT_RGB:
            return HIP_PK_RGB;
        case GST_VIDEO_FORMAT_BGR:
            return HIP_PK_BGR;
        case GST_VIDEO_FORMAT_GRAY8:
            return HIP_PK_GRAY;
        default:
            return -1;
    }
}

static __device__ void sample_packed(const uint8_t *src, int src_pitch, int src_bpp, int kind,
                                     int src_w, int src_h, int sx, int sy, uint8_t *r, uint8_t *g,
                                     uint8_t *b, uint8_t *a)
{
    if (sx < 0)
        sx = 0;
    if (sy < 0)
        sy = 0;
    if (sx >= src_w)
        sx = src_w - 1;
    if (sy >= src_h)
        sy = src_h - 1;
    const uint8_t *px = src + sy * src_pitch + sx * src_bpp;
    *a = 255;
    if (kind == HIP_PK_GRAY) {
        *r = *g = *b = px[0];
        return;
    }
    if (kind == HIP_PK_RGBA) {
        *r = px[0];
        *g = px[1];
        *b = px[2];
        *a = px[3];
        return;
    }
    if (kind == HIP_PK_BGRX) {
        *b = px[0];
        *g = px[1];
        *r = px[2];
        return;
    }
    if (kind == HIP_PK_RGB) {
        *r = px[0];
        *g = px[1];
        *b = px[2];
        return;
    }
    /* BGR */
    *b = px[0];
    *g = px[1];
    *r = px[2];
}

static __device__ void store_packed(uint8_t *dst, int dst_pitch, int dst_bpp, int kind, int x,
                                    int y, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    uint8_t *px = dst + y * dst_pitch + x * dst_bpp;
    if (kind == HIP_PK_GRAY) {
        px[0] = r;
        return;
    }
    if (kind == HIP_PK_RGBA) {
        px[0] = r;
        px[1] = g;
        px[2] = b;
        px[3] = a;
        return;
    }
    if (kind == HIP_PK_BGRX) {
        px[0] = b;
        px[1] = g;
        px[2] = r;
        px[3] = 255;
        return;
    }
    if (kind == HIP_PK_RGB) {
        px[0] = r;
        px[1] = g;
        px[2] = b;
        return;
    }
    px[0] = b;
    px[1] = g;
    px[2] = r;
}

__global__ void conv_packed_kernel(const uint8_t *src, int src_pitch, int src_bpp, int src_kind,
                                   int src_w, int src_h, int crop_l, int crop_t, int crop_w,
                                   int crop_h, uint8_t *dst, int dst_pitch, int dst_bpp,
                                   int dst_kind, int dst_l, int dst_t, int dst_cw, int dst_ch,
                                   int nearest, int flip)
{
    int x = (int)(blockIdx.x * blockDim.x + threadIdx.x);
    int y = (int)(blockIdx.y * blockDim.y + threadIdx.y);
    if (x >= dst_cw || y >= dst_ch)
        return;
    int mx, my;
    map_flip(x, y, dst_cw, dst_ch, flip, &mx, &my);
    uint8_t r, g, b, a;
    if (nearest) {
        int sx = crop_l + (mx * crop_w) / (dst_cw > 0 ? dst_cw : 1);
        int sy = crop_t + (my * crop_h) / (dst_ch > 0 ? dst_ch : 1);
        sample_packed(src, src_pitch, src_bpp, src_kind, src_w, src_h, sx, sy, &r, &g, &b, &a);
    }
    else {
        float fx = (float)crop_l +
                   ((float)mx + 0.5f) * (float)crop_w / (float)(dst_cw > 0 ? dst_cw : 1) - 0.5f;
        float fy = (float)crop_t +
                   ((float)my + 0.5f) * (float)crop_h / (float)(dst_ch > 0 ? dst_ch : 1) - 0.5f;
        int x0 = (int)fx, y0 = (int)fy;
        float tx = fx - (float)x0, ty = fy - (float)y0;
        uint8_t r00, g00, b00, r10, g10, b10, r01, g01, b01, r11, g11, b11, ign;
        sample_packed(src, src_pitch, src_bpp, src_kind, src_w, src_h, x0, y0, &r00, &g00, &b00,
                      &ign);
        sample_packed(src, src_pitch, src_bpp, src_kind, src_w, src_h, x0 + 1, y0, &r10, &g10, &b10,
                      &ign);
        sample_packed(src, src_pitch, src_bpp, src_kind, src_w, src_h, x0, y0 + 1, &r01, &g01, &b01,
                      &ign);
        sample_packed(src, src_pitch, src_bpp, src_kind, src_w, src_h, x0 + 1, y0 + 1, &r11, &g11,
                      &b11, &ign);
        r = clampu8((int)((1 - tx) * (1 - ty) * r00 + tx * (1 - ty) * r10 + (1 - tx) * ty * r01 +
                          tx * ty * r11));
        g = clampu8((int)((1 - tx) * (1 - ty) * g00 + tx * (1 - ty) * g10 + (1 - tx) * ty * g01 +
                          tx * ty * g11));
        b = clampu8((int)((1 - tx) * (1 - ty) * b00 + tx * (1 - ty) * b10 + (1 - tx) * ty * b01 +
                          tx * ty * b11));
        a = 255;
    }
    store_packed(dst, dst_pitch, dst_bpp, dst_kind, dst_l + x, dst_t + y, r, g, b, a);
}

gboolean gst_nv_convert_frame_hip(const GstVideoFrame *in, GstVideoFrame *out,
                                  const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                  gint interpolation, gint flip, gboolean allow_odd)
{
    (void)allow_odd;
    if (!in || !out)
        return FALSE;
    GstVideoFormat inf = GST_VIDEO_FRAME_FORMAT(in);
    GstVideoFormat outf = GST_VIDEO_FRAME_FORMAT(out);
    int rgba_rgba = (inf == GST_VIDEO_FORMAT_RGBA && outf == GST_VIDEO_FORMAT_RGBA);
    int rgba_nv12 = (inf == GST_VIDEO_FORMAT_RGBA && outf == GST_VIDEO_FORMAT_NV12);
    int rgba_i420 = (inf == GST_VIDEO_FORMAT_RGBA && outf == GST_VIDEO_FORMAT_I420);
    int nv12_rgba = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_RGBA);
    int nv12_nv12 = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_NV12);
    int nv12_i420 = (inf == GST_VIDEO_FORMAT_NV12 && outf == GST_VIDEO_FORMAT_I420);
    int i420_rgba = (inf == GST_VIDEO_FORMAT_I420 && outf == GST_VIDEO_FORMAT_RGBA);
    int i420_nv12 = (inf == GST_VIDEO_FORMAT_I420 && outf == GST_VIDEO_FORMAT_NV12);
    int i420_i420 = (inf == GST_VIDEO_FORMAT_I420 && outf == GST_VIDEO_FORMAT_I420);
    int in_pk = hip_pack_kind(inf);
    int out_pk = hip_pack_kind(outf);
    int packed = (in_pk >= 0 && out_pk >= 0);
    if (!rgba_rgba && !rgba_nv12 && !rgba_i420 && !nv12_rgba && !nv12_nv12 && !nv12_i420 &&
        !i420_rgba && !i420_nv12 && !i420_i420 && !packed)
        return FALSE;
    if (!gst_nv_hip_available())
        return FALSE;
    int src_w = (int)GST_VIDEO_FRAME_WIDTH(in);
    int src_h = (int)GST_VIDEO_FRAME_HEIGHT(in);
    int dst_w = (int)GST_VIDEO_FRAME_WIDTH(out);
    int dst_h = (int)GST_VIDEO_FRAME_HEIGHT(out);
    int crop_l = 0, crop_t = 0, crop_w = src_w, crop_h = src_h;
    int dst_l = 0, dst_t = 0, dst_cw = dst_w, dst_ch = dst_h;
    if (src_crop && src_crop->set) {
        crop_l = src_crop->left;
        crop_t = src_crop->top;
        crop_w = src_crop->width;
        crop_h = src_crop->height;
    }
    if (dst_crop && dst_crop->set) {
        dst_l = dst_crop->left;
        dst_t = dst_crop->top;
        dst_cw = dst_crop->width;
        dst_ch = dst_crop->height;
    }
    if (crop_w <= 0 || crop_h <= 0 || dst_cw <= 0 || dst_ch <= 0)
        return FALSE;
    int nearest = (interpolation == 0 || interpolation == 6);
    dim3 block(16, 16);
    dim3 grid((unsigned)((dst_cw + 15) / 16), (unsigned)((dst_ch + 15) / 16));
    if (grid.x == 0)
        grid.x = 1;
    if (grid.y == 0)
        grid.y = 1;

    if (rgba_rgba) {
        int src_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int dst_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
        size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
        void *ds = NULL, *dd = NULL;
        if (hipMalloc(&ds, src_bytes) != hipSuccess)
            return FALSE;
        if (hipMalloc(&dd, dst_bytes) != hipSuccess) {
            (void)hipFree(ds);
            return FALSE;
        }
        const uint8_t *hs = (const uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(in, 0);
        uint8_t *hd = (uint8_t *)GST_VIDEO_FRAME_PLANE_DATA(out, 0);
        if (hipMemcpy(ds, hs, src_bytes, hipMemcpyHostToDevice) != hipSuccess)
            goto fail_rgba;
        hipLaunchKernelGGL(conv_rgba_kernel, grid, block, 0, 0, (const uint8_t *)ds, src_pitch,
                           src_w, src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dd, dst_pitch,
                           dst_w, dst_h, dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            goto fail_rgba;
        if (hipMemcpy(hd, dd, dst_bytes, hipMemcpyDeviceToHost) != hipSuccess)
            goto fail_rgba;
        (void)hipFree(ds);
        (void)hipFree(dd);
        return TRUE;
    fail_rgba:
        (void)hipFree(ds);
        (void)hipFree(dd);
        return FALSE;
    }

    if (packed) {
        int src_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int dst_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int src_bpp = (int)GST_VIDEO_FRAME_COMP_PSTRIDE(in, 0);
        int dst_bpp = (int)GST_VIDEO_FRAME_COMP_PSTRIDE(out, 0);
        if (src_bpp < 1)
            src_bpp = 1;
        if (dst_bpp < 1)
            dst_bpp = 1;
        size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
        size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
        void *ds = NULL, *dd = NULL;
        if (hipMalloc(&ds, src_bytes) != hipSuccess)
            return FALSE;
        if (hipMalloc(&dd, dst_bytes) != hipSuccess) {
            (void)hipFree(ds);
            return FALSE;
        }
        if (hipMemcpy(ds, GST_VIDEO_FRAME_PLANE_DATA(in, 0), src_bytes, hipMemcpyHostToDevice) !=
            hipSuccess)
            goto fail_packed;
        hipLaunchKernelGGL(conv_packed_kernel, grid, block, 0, 0, (const uint8_t *)ds, src_pitch,
                           src_bpp, in_pk, src_w, src_h, crop_l, crop_t, crop_w, crop_h,
                           (uint8_t *)dd, dst_pitch, dst_bpp, out_pk, dst_l, dst_t, dst_cw, dst_ch,
                           nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            goto fail_packed;
        if (hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dd, dst_bytes, hipMemcpyDeviceToHost) !=
            hipSuccess)
            goto fail_packed;
        (void)hipFree(ds);
        (void)hipFree(dd);
        return TRUE;
    fail_packed:
        (void)hipFree(ds);
        (void)hipFree(dd);
        return FALSE;
    }

    if (rgba_nv12) {
        int src_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int duvp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t duvb = (size_t)duvp * (size_t)(dst_h / 2);
        void *ds = NULL, *dy = NULL, *duv = NULL;
        if (hipMalloc(&ds, src_bytes) != hipSuccess)
            return FALSE;
        if (hipMalloc(&dy, dyb) != hipSuccess) {
            (void)hipFree(ds);
            return FALSE;
        }
        if (hipMalloc(&duv, duvb ? duvb : 1) != hipSuccess) {
            (void)hipFree(ds);
            (void)hipFree(dy);
            return FALSE;
        }
        if (hipMemcpy(ds, GST_VIDEO_FRAME_PLANE_DATA(in, 0), src_bytes, hipMemcpyHostToDevice) !=
            hipSuccess)
            goto fail_rgba_nv12;
        hipLaunchKernelGGL(conv_rgba_to_nv12_kernel, grid, block, 0, 0, (const uint8_t *)ds,
                           src_pitch, src_w, src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dy,
                           (uint8_t *)duv, dyp, duvp, dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            goto fail_rgba_nv12;
        if (hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dyb, hipMemcpyDeviceToHost) !=
            hipSuccess)
            goto fail_rgba_nv12;
        if (hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), duv, duvb, hipMemcpyDeviceToHost) !=
            hipSuccess)
            goto fail_rgba_nv12;
        (void)hipFree(ds);
        (void)hipFree(dy);
        (void)hipFree(duv);
        return TRUE;
    fail_rgba_nv12:
        (void)hipFree(ds);
        (void)hipFree(dy);
        (void)hipFree(duv);
        return FALSE;
    }

    if (rgba_i420) {
        int src_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int dupitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        int dvpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 2);
        size_t src_bytes = (size_t)src_pitch * (size_t)src_h;
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t dub = (size_t)dupitch * (size_t)(dst_h / 2);
        size_t dvb = (size_t)dvpitch * (size_t)(dst_h / 2);
        void *ds = NULL, *dy = NULL, *du = NULL, *dv = NULL;
        if (hipMalloc(&ds, src_bytes) != hipSuccess)
            return FALSE;
        if (hipMalloc(&dy, dyb) != hipSuccess) {
            (void)hipFree(ds);
            return FALSE;
        }
        if (hipMalloc(&du, dub ? dub : 1) != hipSuccess) {
            (void)hipFree(ds);
            (void)hipFree(dy);
            return FALSE;
        }
        if (hipMalloc(&dv, dvb ? dvb : 1) != hipSuccess) {
            (void)hipFree(ds);
            (void)hipFree(dy);
            (void)hipFree(du);
            return FALSE;
        }
        if (hipMemcpy(ds, GST_VIDEO_FRAME_PLANE_DATA(in, 0), src_bytes, hipMemcpyHostToDevice) !=
            hipSuccess)
            goto fail_rgba_i420;
        hipLaunchKernelGGL(conv_rgba_to_i420_kernel, grid, block, 0, 0, (const uint8_t *)ds,
                           src_pitch, src_w, src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dy,
                           (uint8_t *)du, (uint8_t *)dv, dyp, dupitch, dvpitch, dst_l, dst_t,
                           dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            goto fail_rgba_i420;
        if (hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dyb, hipMemcpyDeviceToHost) !=
                hipSuccess ||
            hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), du, dub, hipMemcpyDeviceToHost) !=
                hipSuccess ||
            hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 2), dv, dvb, hipMemcpyDeviceToHost) !=
                hipSuccess)
            goto fail_rgba_i420;
        (void)hipFree(ds);
        (void)hipFree(dy);
        (void)hipFree(du);
        (void)hipFree(dv);
        return TRUE;
    fail_rgba_i420:
        (void)hipFree(ds);
        (void)hipFree(dy);
        (void)hipFree(du);
        (void)hipFree(dv);
        return FALSE;
    }

    if (i420_rgba) {
        int syp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int sup = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 1);
        int svp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 2);
        int dst_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        size_t syb = (size_t)syp * (size_t)src_h;
        size_t sub = (size_t)sup * (size_t)(src_h / 2);
        size_t svb = (size_t)svp * (size_t)(src_h / 2);
        size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
        void *sy = NULL, *su = NULL, *sv = NULL, *dd = NULL;
        if (hipMalloc(&sy, syb) != hipSuccess)
            return FALSE;
        if (hipMalloc(&su, sub ? sub : 1) != hipSuccess) {
            (void)hipFree(sy);
            return FALSE;
        }
        if (hipMalloc(&sv, svb ? svb : 1) != hipSuccess) {
            (void)hipFree(sy);
            (void)hipFree(su);
            return FALSE;
        }
        if (hipMalloc(&dd, dst_bytes) != hipSuccess) {
            (void)hipFree(sy);
            (void)hipFree(su);
            (void)hipFree(sv);
            return FALSE;
        }
        if (hipMemcpy(sy, GST_VIDEO_FRAME_PLANE_DATA(in, 0), syb, hipMemcpyHostToDevice) !=
                hipSuccess ||
            hipMemcpy(su, GST_VIDEO_FRAME_PLANE_DATA(in, 1), sub, hipMemcpyHostToDevice) !=
                hipSuccess ||
            hipMemcpy(sv, GST_VIDEO_FRAME_PLANE_DATA(in, 2), svb, hipMemcpyHostToDevice) !=
                hipSuccess)
            goto fail_i420;
        hipLaunchKernelGGL(conv_i420_to_rgba_kernel, grid, block, 0, 0, (const uint8_t *)sy,
                           (const uint8_t *)su, (const uint8_t *)sv, syp, sup, svp, src_w, src_h,
                           crop_l, crop_t, crop_w, crop_h, (uint8_t *)dd, dst_pitch, dst_l, dst_t,
                           dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            goto fail_i420;
        if (hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dd, dst_bytes, hipMemcpyDeviceToHost) !=
            hipSuccess)
            goto fail_i420;
        (void)hipFree(sy);
        (void)hipFree(su);
        (void)hipFree(sv);
        (void)hipFree(dd);
        return TRUE;
    fail_i420:
        (void)hipFree(sy);
        (void)hipFree(su);
        (void)hipFree(sv);
        (void)hipFree(dd);
        return FALSE;
    }

    if (i420_nv12) {
        int syp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int supitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 1);
        int svpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 2);
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int duvp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        size_t syb = (size_t)syp * (size_t)src_h;
        size_t sub = (size_t)supitch * (size_t)(src_h / 2);
        size_t svb = (size_t)svpitch * (size_t)(src_h / 2);
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t duvb = (size_t)duvp * (size_t)(dst_h / 2);
        void *sy = NULL, *su = NULL, *sv = NULL, *dy = NULL, *duv = NULL;
        if (hipMalloc(&sy, syb) != hipSuccess)
            return FALSE;
        if (hipMalloc(&su, sub ? sub : 1) != hipSuccess) {
            (void)hipFree(sy);
            return FALSE;
        }
        if (hipMalloc(&sv, svb ? svb : 1) != hipSuccess) {
            (void)hipFree(sy);
            (void)hipFree(su);
            return FALSE;
        }
        if (hipMalloc(&dy, dyb) != hipSuccess) {
            (void)hipFree(sy);
            (void)hipFree(su);
            (void)hipFree(sv);
            return FALSE;
        }
        if (hipMalloc(&duv, duvb ? duvb : 1) != hipSuccess) {
            (void)hipFree(sy);
            (void)hipFree(su);
            (void)hipFree(sv);
            (void)hipFree(dy);
            return FALSE;
        }
        if (hipMemcpy(sy, GST_VIDEO_FRAME_PLANE_DATA(in, 0), syb, hipMemcpyHostToDevice) !=
                hipSuccess ||
            hipMemcpy(su, GST_VIDEO_FRAME_PLANE_DATA(in, 1), sub, hipMemcpyHostToDevice) !=
                hipSuccess ||
            hipMemcpy(sv, GST_VIDEO_FRAME_PLANE_DATA(in, 2), svb, hipMemcpyHostToDevice) !=
                hipSuccess)
            goto fail_i420_nv12;
        hipLaunchKernelGGL(conv_i420_to_nv12_kernel, grid, block, 0, 0, (const uint8_t *)sy,
                           (const uint8_t *)su, (const uint8_t *)sv, syp, supitch, svpitch, src_w,
                           src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dy, (uint8_t *)duv, dyp,
                           duvp, dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            goto fail_i420_nv12;
        if (hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dyb, hipMemcpyDeviceToHost) !=
                hipSuccess ||
            hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), duv, duvb, hipMemcpyDeviceToHost) !=
                hipSuccess)
            goto fail_i420_nv12;
        (void)hipFree(sy);
        (void)hipFree(su);
        (void)hipFree(sv);
        (void)hipFree(dy);
        (void)hipFree(duv);
        return TRUE;
    fail_i420_nv12:
        (void)hipFree(sy);
        (void)hipFree(su);
        (void)hipFree(sv);
        (void)hipFree(dy);
        (void)hipFree(duv);
        return FALSE;
    }

    if (i420_i420) {
        int syp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int supitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 1);
        int svpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 2);
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int dupitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        int dvpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 2);
        size_t syb = (size_t)syp * (size_t)src_h;
        size_t sub = (size_t)supitch * (size_t)(src_h / 2);
        size_t svb = (size_t)svpitch * (size_t)(src_h / 2);
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t dub = (size_t)dupitch * (size_t)(dst_h / 2);
        size_t dvb = (size_t)dvpitch * (size_t)(dst_h / 2);
        void *sy = NULL, *su = NULL, *sv = NULL, *dy = NULL, *du = NULL, *dv = NULL;
        if (hipMalloc(&sy, syb) != hipSuccess)
            return FALSE;
        if (hipMalloc(&su, sub ? sub : 1) != hipSuccess) {
            (void)hipFree(sy);
            return FALSE;
        }
        if (hipMalloc(&sv, svb ? svb : 1) != hipSuccess) {
            (void)hipFree(sy);
            (void)hipFree(su);
            return FALSE;
        }
        if (hipMalloc(&dy, dyb) != hipSuccess) {
            (void)hipFree(sy);
            (void)hipFree(su);
            (void)hipFree(sv);
            return FALSE;
        }
        if (hipMalloc(&du, dub ? dub : 1) != hipSuccess) {
            (void)hipFree(sy);
            (void)hipFree(su);
            (void)hipFree(sv);
            (void)hipFree(dy);
            return FALSE;
        }
        if (hipMalloc(&dv, dvb ? dvb : 1) != hipSuccess) {
            (void)hipFree(sy);
            (void)hipFree(su);
            (void)hipFree(sv);
            (void)hipFree(dy);
            (void)hipFree(du);
            return FALSE;
        }
        if (hipMemcpy(sy, GST_VIDEO_FRAME_PLANE_DATA(in, 0), syb, hipMemcpyHostToDevice) !=
                hipSuccess ||
            hipMemcpy(su, GST_VIDEO_FRAME_PLANE_DATA(in, 1), sub, hipMemcpyHostToDevice) !=
                hipSuccess ||
            hipMemcpy(sv, GST_VIDEO_FRAME_PLANE_DATA(in, 2), svb, hipMemcpyHostToDevice) !=
                hipSuccess)
            goto fail_i420_i420;
        hipLaunchKernelGGL(conv_i420_scale_kernel, grid, block, 0, 0, (const uint8_t *)sy,
                           (const uint8_t *)su, (const uint8_t *)sv, syp, supitch, svpitch, src_w,
                           src_h, crop_l, crop_t, crop_w, crop_h, (uint8_t *)dy, (uint8_t *)du,
                           (uint8_t *)dv, dyp, dupitch, dvpitch, dst_l, dst_t, dst_cw, dst_ch,
                           nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            goto fail_i420_i420;
        if (hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dyb, hipMemcpyDeviceToHost) !=
                hipSuccess ||
            hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), du, dub, hipMemcpyDeviceToHost) !=
                hipSuccess ||
            hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 2), dv, dvb, hipMemcpyDeviceToHost) !=
                hipSuccess)
            goto fail_i420_i420;
        (void)hipFree(sy);
        (void)hipFree(su);
        (void)hipFree(sv);
        (void)hipFree(dy);
        (void)hipFree(du);
        (void)hipFree(dv);
        return TRUE;
    fail_i420_i420:
        (void)hipFree(sy);
        (void)hipFree(su);
        (void)hipFree(sv);
        (void)hipFree(dy);
        (void)hipFree(du);
        (void)hipFree(dv);
        return FALSE;
    }

    if (nv12_i420) {
        int syp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
        int suvp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 1);
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int dupitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        int dvpitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 2);
        size_t syb = (size_t)syp * (size_t)src_h;
        size_t suvb = (size_t)suvp * (size_t)(src_h / 2);
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t dub = (size_t)dupitch * (size_t)(dst_h / 2);
        size_t dvb = (size_t)dvpitch * (size_t)(dst_h / 2);
        void *sy = NULL, *suv = NULL, *dy = NULL, *du = NULL, *dv = NULL;
        if (hipMalloc(&sy, syb) != hipSuccess)
            return FALSE;
        if (hipMalloc(&suv, suvb ? suvb : 1) != hipSuccess) {
            (void)hipFree(sy);
            return FALSE;
        }
        if (hipMalloc(&dy, dyb) != hipSuccess) {
            (void)hipFree(sy);
            (void)hipFree(suv);
            return FALSE;
        }
        if (hipMalloc(&du, dub ? dub : 1) != hipSuccess) {
            (void)hipFree(sy);
            (void)hipFree(suv);
            (void)hipFree(dy);
            return FALSE;
        }
        if (hipMalloc(&dv, dvb ? dvb : 1) != hipSuccess) {
            (void)hipFree(sy);
            (void)hipFree(suv);
            (void)hipFree(dy);
            (void)hipFree(du);
            return FALSE;
        }
        if (hipMemcpy(sy, GST_VIDEO_FRAME_PLANE_DATA(in, 0), syb, hipMemcpyHostToDevice) !=
                hipSuccess ||
            hipMemcpy(suv, GST_VIDEO_FRAME_PLANE_DATA(in, 1), suvb, hipMemcpyHostToDevice) !=
                hipSuccess)
            goto fail_nv12_i420;
        hipLaunchKernelGGL(conv_nv12_to_i420_kernel, grid, block, 0, 0, (const uint8_t *)sy,
                           (const uint8_t *)suv, syp, suvp, src_w, src_h, crop_l, crop_t, crop_w,
                           crop_h, (uint8_t *)dy, (uint8_t *)du, (uint8_t *)dv, dyp, dupitch,
                           dvpitch, dst_l, dst_t, dst_cw, dst_ch, nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            goto fail_nv12_i420;
        if (hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dyb, hipMemcpyDeviceToHost) !=
                hipSuccess ||
            hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), du, dub, hipMemcpyDeviceToHost) !=
                hipSuccess ||
            hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 2), dv, dvb, hipMemcpyDeviceToHost) !=
                hipSuccess)
            goto fail_nv12_i420;
        (void)hipFree(sy);
        (void)hipFree(suv);
        (void)hipFree(dy);
        (void)hipFree(du);
        (void)hipFree(dv);
        return TRUE;
    fail_nv12_i420:
        (void)hipFree(sy);
        (void)hipFree(suv);
        (void)hipFree(dy);
        (void)hipFree(du);
        (void)hipFree(dv);
        return FALSE;
    }

    int syp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 0);
    int suvp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(in, 1);
    size_t syb = (size_t)syp * (size_t)src_h;
    size_t suvb = (size_t)suvp * (size_t)(src_h / 2);
    void *dy = NULL, *duv = NULL, *sy = NULL, *suv = NULL;
    if (hipMalloc(&sy, syb) != hipSuccess)
        return FALSE;
    if (hipMalloc(&suv, suvb ? suvb : 1) != hipSuccess) {
        (void)hipFree(sy);
        return FALSE;
    }
    if (hipMemcpy(sy, GST_VIDEO_FRAME_PLANE_DATA(in, 0), syb, hipMemcpyHostToDevice) != hipSuccess)
        goto fail_nv;
    if (hipMemcpy(suv, GST_VIDEO_FRAME_PLANE_DATA(in, 1), suvb, hipMemcpyHostToDevice) !=
        hipSuccess)
        goto fail_nv;

    if (nv12_rgba) {
        int dst_pitch = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        size_t dst_bytes = (size_t)dst_pitch * (size_t)dst_h;
        if (hipMalloc(&dy, dst_bytes) != hipSuccess)
            goto fail_nv;
        hipLaunchKernelGGL(conv_nv12_to_rgba_kernel, grid, block, 0, 0, (const uint8_t *)sy,
                           (const uint8_t *)suv, syp, suvp, src_w, src_h, crop_l, crop_t, crop_w,
                           crop_h, (uint8_t *)dy, dst_pitch, dst_l, dst_t, dst_cw, dst_ch, nearest,
                           flip);
        if (hipDeviceSynchronize() != hipSuccess)
            goto fail_nv;
        if (hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dst_bytes, hipMemcpyDeviceToHost) !=
            hipSuccess)
            goto fail_nv;
        (void)hipFree(sy);
        (void)hipFree(suv);
        (void)hipFree(dy);
        return TRUE;
    }

    /* NV12 → NV12 */
    {
        int dyp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 0);
        int duvp = (int)GST_VIDEO_FRAME_PLANE_STRIDE(out, 1);
        size_t dyb = (size_t)dyp * (size_t)dst_h;
        size_t duvb = (size_t)duvp * (size_t)(dst_h / 2);
        if (hipMalloc(&dy, dyb) != hipSuccess)
            goto fail_nv;
        if (hipMalloc(&duv, duvb ? duvb : 1) != hipSuccess)
            goto fail_nv;
        hipLaunchKernelGGL(conv_nv12_scale_kernel, grid, block, 0, 0, (const uint8_t *)sy,
                           (const uint8_t *)suv, syp, suvp, src_w, src_h, crop_l, crop_t, crop_w,
                           crop_h, (uint8_t *)dy, (uint8_t *)duv, dyp, duvp, dst_cw, dst_ch,
                           nearest, flip);
        if (hipDeviceSynchronize() != hipSuccess)
            goto fail_nv;
        if (hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 0), dy, dyb, hipMemcpyDeviceToHost) !=
            hipSuccess)
            goto fail_nv;
        if (hipMemcpy(GST_VIDEO_FRAME_PLANE_DATA(out, 1), duv, duvb, hipMemcpyDeviceToHost) !=
            hipSuccess)
            goto fail_nv;
        (void)hipFree(sy);
        (void)hipFree(suv);
        (void)hipFree(dy);
        (void)hipFree(duv);
        return TRUE;
    }
fail_nv:
    (void)hipFree(sy);
    (void)hipFree(suv);
    (void)hipFree(dy);
    (void)hipFree(duv);
    return FALSE;
}
