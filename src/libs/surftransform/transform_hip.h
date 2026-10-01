/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVBUFSURFTRANSFORM_HIP_H
#define NVBUFSURFTRANSFORM_HIP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    NVBST_FMT_RGBA = 0,
    NVBST_FMT_BGRA,
    NVBST_FMT_RGBX,
    NVBST_FMT_BGRX,
    NVBST_FMT_RGB,
    NVBST_FMT_BGR,
    NVBST_FMT_GRAY8,
    NVBST_FMT_NV12,
    NVBST_FMT_ARGB,
    NVBST_FMT_ABGR,
    NVBST_FMT_NV12_ER,
    NVBST_FMT_NV12_709,
    NVBST_FMT_NV12_709_ER,
    NVBST_FMT_YUV420,
    NVBST_FMT_YUV420_ER,
    NVBST_FMT_UNKNOWN = 255
};

typedef struct NvbstHipJob {
    const uint8_t *src0;
    const uint8_t *src1;
    uint8_t *dst0;
    uint8_t *dst1;
    int src_pitch0;
    int src_pitch1;
    int dst_pitch0;
    int dst_pitch1;
    int src_w;
    int src_h;
    int dst_w;
    int dst_h;
    int src_fmt;
    int dst_fmt;
    int src_left;
    int src_top;
    int src_crop_w;
    int src_crop_h;
    int dst_left;
    int dst_top;
    int dst_crop_w;
    int dst_crop_h;
    int nearest;
    int flip;
    int gpu_id;
    void *stream; /* hipStream_t or NULL */
    const uint8_t *src2;
    uint8_t *dst2;
    int src_pitch2;
    int dst_pitch2;
    int filter; /* NvBufSurfTransform_Inter; used by the scale/convert kernel */
} NvbstHipJob;

/* dst = (src0 * alpha + src1 * (255 - alpha)) / 255 per frozen header. */
typedef struct NvbstHipBlendJob {
    const uint8_t *src0_0;
    const uint8_t *src0_1;
    const uint8_t *src1_0;
    const uint8_t *src1_1;
    const uint8_t *alpha0;
    const uint8_t *alpha1;
    uint8_t *dst0;
    uint8_t *dst1;
    int src0_pitch0;
    int src0_pitch1;
    int src1_pitch0;
    int src1_pitch1;
    int alpha_pitch0;
    int alpha_pitch1;
    int dst_pitch0;
    int dst_pitch1;
    int w;
    int h;
    int src0_w;
    int src0_h;
    int src1_w;
    int src1_h;
    int alpha_w;
    int alpha_h;
    int dst_w;
    int dst_h;
    int src0_fmt;
    int src1_fmt;
    int alpha_fmt;
    int dst_fmt;
    int has_bg;
    int nearest;
    uint8_t bg_r;
    uint8_t bg_g;
    uint8_t bg_b;
    uint8_t bg_a;
    int gpu_id;
    void *stream;
} NvbstHipBlendJob;

int nvbst_hip_available(void);
int nvbst_hip_device_valid(int gpu_id);
int nvbst_hip_run(const NvbstHipJob *job);
int nvbst_hip_run_contract(const NvbstHipJob *job);
int nvbst_hip_run_contract_from_host(const NvbstHipJob *job, const size_t src_bytes[3],
                                     const size_t dst_bytes[3]);
int nvbst_hip_memcpy(int gpu_id, void *dst, const void *src, size_t n);

#ifdef NVBST_CONTRACT_IMPL
#ifdef __cplusplus
} /* __host__ __device__ math cannot live inside extern "C". */
#endif
#include <math.h>
#include <string.h>

#ifdef __HIPCC__
#define NVBST_HD static __host__ __device__ inline
#else
#define NVBST_HD static inline
#endif

typedef struct NvbstColor {
    float r, g, b, a;
} NvbstColor;

NVBST_HD int nvbst_mini(int a, int b)
{
    return a < b ? a : b;
}
NVBST_HD int nvbst_maxi(int a, int b)
{
    return a > b ? a : b;
}
NVBST_HD int nvbst_clampi(int x, int lo, int hi)
{
    return nvbst_maxi(lo, nvbst_mini(x, hi));
}
NVBST_HD uint8_t nvbst_u8(float x)
{
    if (x <= 0.f)
        return 0;
    if (x >= 255.f)
        return 255;
    return (uint8_t)(x + 0.5f);
}
NVBST_HD int nvbst_is_nv12(int f)
{
    return f == NVBST_FMT_NV12 || f == NVBST_FMT_NV12_ER || f == NVBST_FMT_NV12_709 ||
           f == NVBST_FMT_NV12_709_ER;
}
NVBST_HD int nvbst_is_yuv420(int f)
{
    return f == NVBST_FMT_YUV420 || f == NVBST_FMT_YUV420_ER;
}
NVBST_HD int nvbst_is_yuv(int f)
{
    return nvbst_is_nv12(f) || nvbst_is_yuv420(f);
}
NVBST_HD int nvbst_full_range(int f)
{
    return f == NVBST_FMT_NV12_ER || f == NVBST_FMT_NV12_709_ER || f == NVBST_FMT_YUV420_ER;
}
NVBST_HD void nvbst_krkb(int f, float *kr, float *kb)
{
    if (f == NVBST_FMT_NV12_709 || f == NVBST_FMT_NV12_709_ER) {
        *kr = 0.2126f;
        *kb = 0.0722f;
    }
    else {
        *kr = 0.299f;
        *kb = 0.114f;
    }
}

NVBST_HD NvbstColor nvbst_from_yuv(int fmt, int y8, int u8, int v8)
{
    float kr, kb, kg, y, pb, pr, r, g, b;
    NvbstColor c;
    nvbst_krkb(fmt, &kr, &kb);
    kg = 1.f - kr - kb;
    if (nvbst_full_range(fmt)) {
        y = (float)y8 / 255.f;
        pb = ((float)u8 - 128.f) / 255.f;
        pr = ((float)v8 - 128.f) / 255.f;
    }
    else {
        y = ((float)y8 - 16.f) / 219.f;
        pb = ((float)u8 - 128.f) / 224.f;
        pr = ((float)v8 - 128.f) / 224.f;
    }
    r = y + 2.f * (1.f - kr) * pr;
    b = y + 2.f * (1.f - kb) * pb;
    g = (y - kr * r - kb * b) / kg;
    c.r = r * 255.f;
    c.g = g * 255.f;
    c.b = b * 255.f;
    c.a = 255.f;
    return c;
}

NVBST_HD void nvbst_to_yuv(int fmt, NvbstColor c, int *y8, int *u8, int *v8)
{
    float kr, kb, kg, r, g, b, y, pb, pr;
    nvbst_krkb(fmt, &kr, &kb);
    kg = 1.f - kr - kb;
    r = c.r / 255.f;
    g = c.g / 255.f;
    b = c.b / 255.f;
    y = kr * r + kg * g + kb * b;
    pb = 0.5f * (b - y) / (1.f - kb);
    pr = 0.5f * (r - y) / (1.f - kr);
    if (nvbst_full_range(fmt)) {
        *y8 = (int)nvbst_u8(y * 255.f);
        *u8 = (int)nvbst_u8(128.f + 255.f * pb);
        *v8 = (int)nvbst_u8(128.f + 255.f * pr);
    }
    else {
        *y8 = (int)nvbst_u8(16.f + 219.f * y);
        *u8 = (int)nvbst_u8(128.f + 224.f * pb);
        *v8 = (int)nvbst_u8(128.f + 224.f * pr);
    }
}

NVBST_HD NvbstColor nvbst_read(const NvbstHipJob *j, int x, int y)
{
    NvbstColor c;
    int bpp;
    const uint8_t *px;
    c.r = c.g = c.b = 0.f;
    c.a = 255.f;
    x = nvbst_clampi(x, j->src_left, j->src_left + j->src_crop_w - 1);
    y = nvbst_clampi(y, j->src_top, j->src_top + j->src_crop_h - 1);
    if (nvbst_is_yuv(j->src_fmt)) {
        int Y = j->src0[y * j->src_pitch0 + x];
        int U, V;
        if (nvbst_is_yuv420(j->src_fmt)) {
            U = j->src1[(y / 2) * j->src_pitch1 + x / 2];
            V = j->src2[(y / 2) * j->src_pitch2 + x / 2];
        }
        else {
            int uvx = x & ~1;
            U = j->src1[(y / 2) * j->src_pitch1 + uvx];
            V = j->src1[(y / 2) * j->src_pitch1 + uvx + 1];
        }
        return nvbst_from_yuv(j->src_fmt, Y, U, V);
    }
    if (j->src_fmt == NVBST_FMT_GRAY8) {
        float Y = (float)j->src0[y * j->src_pitch0 + x];
        c.r = c.g = c.b = Y;
        return c;
    }
    bpp = (j->src_fmt == NVBST_FMT_RGB || j->src_fmt == NVBST_FMT_BGR) ? 3 : 4;
    px = j->src0 + y * j->src_pitch0 + x * bpp;
    if (j->src_fmt == NVBST_FMT_RGBA || j->src_fmt == NVBST_FMT_RGBX ||
        j->src_fmt == NVBST_FMT_RGB) {
        c.r = px[0];
        c.g = px[1];
        c.b = px[2];
        if (j->src_fmt == NVBST_FMT_RGBA)
            c.a = px[3];
    }
    else if (j->src_fmt == NVBST_FMT_BGRA || j->src_fmt == NVBST_FMT_BGRX ||
             j->src_fmt == NVBST_FMT_BGR) {
        c.b = px[0];
        c.g = px[1];
        c.r = px[2];
        if (j->src_fmt == NVBST_FMT_BGRA)
            c.a = px[3];
    }
    else if (j->src_fmt == NVBST_FMT_ARGB) {
        c.a = px[0];
        c.r = px[1];
        c.g = px[2];
        c.b = px[3];
    }
    else if (j->src_fmt == NVBST_FMT_ABGR) {
        c.a = px[0];
        c.b = px[1];
        c.g = px[2];
        c.r = px[3];
    }
    return c;
}

NVBST_HD void nvbst_map_flip(int ox, int oy, int dw, int dh, int flip, int *mx, int *my)
{
    switch (flip) {
        case 1:
            *mx = oy;
            *my = dw - 1 - ox;
            return;
        case 2:
            *mx = dw - 1 - ox;
            *my = dh - 1 - oy;
            return;
        case 3:
            *mx = dh - 1 - oy;
            *my = ox;
            return;
        case 4:
            *mx = ox;
            *my = dh - 1 - oy;
            return;
        case 5:
            *mx = dw - 1 - ox;
            *my = oy;
            return;
        case 6:
            *mx = oy;
            *my = ox;
            return;
        case 7:
            *mx = dh - 1 - oy;
            *my = dw - 1 - ox;
            return;
        default:
            *mx = ox;
            *my = oy;
            return;
    }
}

NVBST_HD float nvbst_cubic(float x)
{
    float ax = x < 0.f ? -x : x;
    const float a = -0.5f;
    if (ax <= 1.f)
        return (a + 2.f) * ax * ax * ax - (a + 3.f) * ax * ax + 1.f;
    if (ax < 2.f)
        return a * ax * ax * ax - 5.f * a * ax * ax + 8.f * a * ax - 4.f * a;
    return 0.f;
}

NVBST_HD float nvbst_sinc(float x)
{
    const float pi = 3.14159265358979323846f;
    if (x == 0.f)
        return 1.f;
    return sinf(pi * x) / (pi * x);
}

NVBST_HD float nvbst_lanczos(float x)
{
    float ax = x < 0.f ? -x : x;
    if (ax >= 3.f)
        return 0.f;
    return nvbst_sinc(x) * nvbst_sinc(x / 3.f);
}

NVBST_HD NvbstColor nvbst_add_weighted(NvbstColor acc, NvbstColor s, float w)
{
    acc.r += s.r * w;
    acc.g += s.g * w;
    acc.b += s.b * w;
    acc.a += s.a * w;
    return acc;
}

NVBST_HD NvbstColor nvbst_filter(const NvbstHipJob *j, int mx, int my)
{
    int dw = j->dst_crop_w > 0 ? j->dst_crop_w : 1;
    int dh = j->dst_crop_h > 0 ? j->dst_crop_h : 1;
    int sw = j->src_crop_w;
    int sh = j->src_crop_h;
    int filter = j->filter;
    int down = (long)sw * (long)sh > (long)dw * (long)dh;
    NvbstColor z;
    /* Quarter turns and transposes exchange the destination sampling axes. */
    if (j->flip == 1 || j->flip == 3 || j->flip == 6 || j->flip == 7) {
        int tmp = dw;
        dw = dh;
        dh = tmp;
    }
    z.r = z.g = z.b = z.a = 0.f;
    if (filter == 5 || filter == 6 || filter == 0) { /* Algo4, Default, Nearest */
        int sx = j->src_left + (int)(((int64_t)2 * mx + 1) * sw / ((int64_t)2 * dw));
        int sy = j->src_top + (int)(((int64_t)2 * my + 1) * sh / ((int64_t)2 * dh));
        return nvbst_read(j, sx, sy);
    }
    if (filter == 3 && down) { /* Algo2 area when shrinking */
        float x0 = (float)j->src_left + (float)mx * (float)sw / (float)dw;
        float x1 = (float)j->src_left + (float)(mx + 1) * (float)sw / (float)dw;
        float y0 = (float)j->src_top + (float)my * (float)sh / (float)dh;
        float y1 = (float)j->src_top + (float)(my + 1) * (float)sh / (float)dh;
        int ix0 = (int)x0;
        int iy0 = (int)y0;
        int ix1 = (int)(x1 + 0.9999f);
        int iy1 = (int)(y1 + 0.9999f);
        float area = 0.f;
        NvbstColor acc = z;
        int x, y;
        if (ix1 <= ix0)
            ix1 = ix0 + 1;
        if (iy1 <= iy0)
            iy1 = iy0 + 1;
        for (y = iy0; y < iy1; y++)
            for (x = ix0; x < ix1; x++) {
                float wx0 = x < x0 ? x0 : (float)x;
                float wx1 = (x + 1) > x1 ? x1 : (float)(x + 1);
                float wy0 = y < y0 ? y0 : (float)y;
                float wy1 = (y + 1) > y1 ? y1 : (float)(y + 1);
                float w = (wx1 - wx0) * (wy1 - wy0);
                if (w > 0.f) {
                    acc = nvbst_add_weighted(acc, nvbst_read(j, x, y), w);
                    area += w;
                }
            }
        if (area <= 0.f)
            return nvbst_read(j, ix0, iy0);
        acc.r /= area;
        acc.g /= area;
        acc.b /= area;
        acc.a /= area;
        return acc;
    }
    if (filter == 1) { /* bilinear */
        float fx = (float)j->src_left + ((float)mx + 0.5f) * (float)sw / (float)dw - 0.5f;
        float fy = (float)j->src_top + ((float)my + 0.5f) * (float)sh / (float)dh - 0.5f;
        int x0 = (int)floorf(fx);
        int y0 = (int)floorf(fy);
        float tx = fx - (float)x0;
        float ty = fy - (float)y0;
        NvbstColor c00 = nvbst_read(j, x0, y0);
        NvbstColor c10 = nvbst_read(j, x0 + 1, y0);
        NvbstColor c01 = nvbst_read(j, x0, y0 + 1);
        NvbstColor c11 = nvbst_read(j, x0 + 1, y0 + 1);
        NvbstColor o;
        o.r = (1 - tx) * (1 - ty) * c00.r + tx * (1 - ty) * c10.r + (1 - tx) * ty * c01.r +
              tx * ty * c11.r;
        o.g = (1 - tx) * (1 - ty) * c00.g + tx * (1 - ty) * c10.g + (1 - tx) * ty * c01.g +
              tx * ty * c11.g;
        o.b = (1 - tx) * (1 - ty) * c00.b + tx * (1 - ty) * c10.b + (1 - tx) * ty * c01.b +
              tx * ty * c11.b;
        o.a = (1 - tx) * (1 - ty) * c00.a + tx * (1 - ty) * c10.a + (1 - tx) * ty * c01.a +
              tx * ty * c11.a;
        return o;
    }
    {
        /* Algo1 cubic, Algo2 upscale cubic, Algo3 Lanczos3 */
        float fx = (float)j->src_left + ((float)mx + 0.5f) * (float)sw / (float)dw - 0.5f;
        float fy = (float)j->src_top + ((float)my + 0.5f) * (float)sh / (float)dh - 0.5f;
        int x0 = (int)floorf(fx);
        int y0 = (int)floorf(fy);
        float tx = fx - (float)x0;
        float ty = fy - (float)y0;
        int rad = filter == 4 ? 3 : 2;
        int taps = rad * 2;
        float wxs = 0.f, wys = 0.f;
        NvbstColor o = z;
        int ix, iy;
        for (ix = 0; ix < taps; ix++) {
            float d = (float)(ix - rad + 1) - tx;
            wxs += filter == 4 ? nvbst_lanczos(d) : nvbst_cubic(d);
        }
        for (iy = 0; iy < taps; iy++) {
            float d = (float)(iy - rad + 1) - ty;
            wys += filter == 4 ? nvbst_lanczos(d) : nvbst_cubic(d);
        }
        if (wxs == 0.f)
            wxs = 1.f;
        if (wys == 0.f)
            wys = 1.f;
        for (iy = 0; iy < taps; iy++) {
            float dy = (float)(iy - rad + 1) - ty;
            float wy = (filter == 4 ? nvbst_lanczos(dy) : nvbst_cubic(dy)) / wys;
            for (ix = 0; ix < taps; ix++) {
                float dx = (float)(ix - rad + 1) - tx;
                float wx = (filter == 4 ? nvbst_lanczos(dx) : nvbst_cubic(dx)) / wxs;
                o = nvbst_add_weighted(o, nvbst_read(j, x0 + ix - rad + 1, y0 + iy - rad + 1),
                                       wx * wy);
            }
        }
        return o;
    }
}

NVBST_HD void nvbst_write_rgb(const NvbstHipJob *j, int x, int y, NvbstColor c)
{
    int bpp;
    uint8_t *px;
    uint8_t r = nvbst_u8(c.r), g = nvbst_u8(c.g), b = nvbst_u8(c.b), a = nvbst_u8(c.a);
    if (x < 0 || y < 0 || x >= j->dst_w || y >= j->dst_h)
        return;
    if (j->dst_fmt == NVBST_FMT_GRAY8) {
        float kr = 0.299f, kb = 0.114f;
        j->dst0[y * j->dst_pitch0 + x] = nvbst_u8(kr * c.r + (1.f - kr - kb) * c.g + kb * c.b);
        return;
    }
    if (nvbst_is_yuv(j->dst_fmt)) {
        int Y, U, V;
        nvbst_to_yuv(j->dst_fmt, c, &Y, &U, &V);
        j->dst0[y * j->dst_pitch0 + x] = (uint8_t)Y;
        (void)U;
        (void)V;
        return;
    }
    bpp = (j->dst_fmt == NVBST_FMT_RGB || j->dst_fmt == NVBST_FMT_BGR) ? 3 : 4;
    px = j->dst0 + y * j->dst_pitch0 + x * bpp;
    if (j->dst_fmt == NVBST_FMT_RGBA || j->dst_fmt == NVBST_FMT_RGB ||
        j->dst_fmt == NVBST_FMT_RGBX) {
        px[0] = r;
        px[1] = g;
        px[2] = b;
        if (bpp == 4)
            px[3] = j->dst_fmt == NVBST_FMT_RGBA ? a : 255;
    }
    else if (j->dst_fmt == NVBST_FMT_BGRA || j->dst_fmt == NVBST_FMT_BGR ||
             j->dst_fmt == NVBST_FMT_BGRX) {
        px[0] = b;
        px[1] = g;
        px[2] = r;
        if (bpp == 4)
            px[3] = j->dst_fmt == NVBST_FMT_BGRA ? a : 255;
    }
    else if (j->dst_fmt == NVBST_FMT_ARGB) {
        px[0] = a;
        px[1] = r;
        px[2] = g;
        px[3] = b;
    }
    else if (j->dst_fmt == NVBST_FMT_ABGR) {
        px[0] = a;
        px[1] = b;
        px[2] = g;
        px[3] = r;
    }
}

NVBST_HD void nvbst_write_chroma(const NvbstHipJob *j, int x, int y)
{
    int cx, cy, x0, y0, x1, y1, ix, iy, n = 0;
    float u = 0.f, v = 0.f;
    if (!nvbst_is_yuv(j->dst_fmt))
        return;
    cx = x / 2;
    cy = y / 2;
    x0 = nvbst_maxi(cx * 2, j->dst_left);
    y0 = nvbst_maxi(cy * 2, j->dst_top);
    x1 = nvbst_mini(cx * 2 + 2, j->dst_left + j->dst_crop_w);
    y1 = nvbst_mini(cy * 2 + 2, j->dst_top + j->dst_crop_h);
    if (x != x0 || y != y0)
        return;
    for (iy = y0; iy < y1; iy++) {
        for (ix = x0; ix < x1; ix++) {
            int mx, my, Y, U, V;
            NvbstColor c;
            nvbst_map_flip(ix - j->dst_left, iy - j->dst_top, j->dst_crop_w, j->dst_crop_h, j->flip,
                           &mx, &my);
            c = nvbst_filter(j, mx, my);
            nvbst_to_yuv(j->dst_fmt, c, &Y, &U, &V);
            u += (float)U;
            v += (float)V;
            n++;
            (void)Y;
        }
    }
    if (!n)
        return;
    u /= (float)n;
    v /= (float)n;
    if (nvbst_is_yuv420(j->dst_fmt)) {
        j->dst1[cy * j->dst_pitch1 + cx] = nvbst_u8(u);
        j->dst2[cy * j->dst_pitch2 + cx] = nvbst_u8(v);
    }
    else {
        j->dst1[cy * j->dst_pitch1 + cx * 2] = nvbst_u8(u);
        j->dst1[cy * j->dst_pitch1 + cx * 2 + 1] = nvbst_u8(v);
    }
}

NVBST_HD void nvbst_contract_pixel(const NvbstHipJob *j, int ox, int oy)
{
    int mx, my, x, y;
    if (ox < 0 || oy < 0 || ox >= j->dst_crop_w || oy >= j->dst_crop_h)
        return;
    nvbst_map_flip(ox, oy, j->dst_crop_w, j->dst_crop_h, j->flip, &mx, &my);
    x = j->dst_left + ox;
    y = j->dst_top + oy;
    nvbst_write_rgb(j, x, y, nvbst_filter(j, mx, my));
    nvbst_write_chroma(j, x, y);
}

static inline int nvbst_contract_identity(const NvbstHipJob *j)
{
    return j->src_fmt == j->dst_fmt && j->flip == 0 && j->src_left == 0 && j->src_top == 0 &&
           j->dst_left == 0 && j->dst_top == 0 && j->src_crop_w == j->src_w &&
           j->src_crop_h == j->src_h && j->dst_crop_w == j->dst_w && j->dst_crop_h == j->dst_h &&
           j->src_w == j->dst_w && j->src_h == j->dst_h;
}

/* Active row sizes. NV12 chroma is interleaved, so an odd width still stores a full UV pair. */
static inline void nvbst_row_layout(int fmt, int w, int h, int row_bytes[3], int rows[3])
{
    row_bytes[0] = row_bytes[1] = row_bytes[2] = 0;
    rows[0] = rows[1] = rows[2] = 0;
    if (w <= 0 || h <= 0)
        return;
    rows[0] = h;
    if (fmt == NVBST_FMT_RGB || fmt == NVBST_FMT_BGR)
        row_bytes[0] = w * 3;
    else if (fmt == NVBST_FMT_GRAY8)
        row_bytes[0] = w;
    else if (nvbst_is_nv12(fmt)) {
        row_bytes[0] = w;
        row_bytes[1] = ((w + 1) / 2) * 2;
        rows[1] = (h + 1) / 2;
    }
    else if (nvbst_is_yuv420(fmt)) {
        row_bytes[0] = w;
        row_bytes[1] = (w + 1) / 2;
        row_bytes[2] = row_bytes[1];
        rows[1] = (h + 1) / 2;
        rows[2] = rows[1];
    }
    else
        row_bytes[0] = w * 4;
}

static inline void nvbst_copy_plane(uint8_t *d, int dp, const uint8_t *s, int sp, int bytes,
                                    int rows)
{
    int y;
    if (!d || !s || bytes <= 0 || rows <= 0)
        return;
    for (y = 0; y < rows; y++)
        memcpy(d + (size_t)y * (size_t)dp, s + (size_t)y * (size_t)sp, (size_t)bytes);
}

static inline void nvbst_contract_host(const NvbstHipJob *j)
{
    int oy, ox;
    if (nvbst_contract_identity(j)) {
        int row_bytes[3], rows[3];
        nvbst_row_layout(j->src_fmt, j->src_w, j->src_h, row_bytes, rows);
        nvbst_copy_plane(j->dst0, j->dst_pitch0, j->src0, j->src_pitch0, row_bytes[0], rows[0]);
        nvbst_copy_plane(j->dst1, j->dst_pitch1, j->src1, j->src_pitch1, row_bytes[1], rows[1]);
        nvbst_copy_plane(j->dst2, j->dst_pitch2, j->src2, j->src_pitch2, row_bytes[2], rows[2]);
        return;
    }
    for (oy = 0; oy < j->dst_crop_h; oy++)
        for (ox = 0; ox < j->dst_crop_w; ox++)
            nvbst_contract_pixel(j, ox, oy);
}
#ifdef __cplusplus
extern "C" {
#endif
#endif /* NVBST_CONTRACT_IMPL */

/* Host-pointer variant: stages through device malloc. src/dst in job are host. */
int nvbst_hip_run_from_host(const NvbstHipJob *job, size_t src0_bytes, size_t src1_bytes,
                            size_t dst0_bytes, size_t dst1_bytes);
int nvbst_hip_run_blend(const NvbstHipBlendJob *job);
int nvbst_hip_run_blend_from_host(const NvbstHipBlendJob *job, size_t s00, size_t s01, size_t s10,
                                  size_t s11, size_t a0, size_t a1, size_t d0, size_t d1);

#ifdef __cplusplus
}
#endif
#endif
