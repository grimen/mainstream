/* SPDX-License-Identifier: Apache-2.0 */
/* Shared clean-room sampling rules for the CPU and HIP compositors. */
#ifndef MAINSTREAM_COMPOSITE_PIXEL_H
#define MAINSTREAM_COMPOSITE_PIXEL_H
#include "nvbufsurftransform.h"
#include <math.h>
#include <stddef.h>
#ifdef __HIPCC__
#define CP_INLINE static __host__ __device__ inline
#else
#define CP_INLINE static inline
#endif

typedef struct {
    unsigned char *plane[2];
    size_t pitch[2], bytes[2];
    unsigned width, height;
    NvBufSurfaceColorFormat format;
    int device;
} CompositeImage;

typedef struct {
    CompositeImage src, dst, background;
    NvBufSurfTransformRect sr, dr;
    int filter;
    int blend;
    float alpha;
    int has_color_bg;
    float color_bg[4];
} CompositeJob;

CP_INLINE int cp_nv12(NvBufSurfaceColorFormat f)
{
    return f == NVBUF_COLOR_FORMAT_NV12 || f == NVBUF_COLOR_FORMAT_NV12_ER ||
           f == NVBUF_COLOR_FORMAT_NV12_709 || f == NVBUF_COLOR_FORMAT_NV12_709_ER;
}
CP_INLINE int cp_bpp(NvBufSurfaceColorFormat f)
{
    if (cp_nv12(f) || f == NVBUF_COLOR_FORMAT_GRAY8)
        return 1;
    if (f == NVBUF_COLOR_FORMAT_RGB || f == NVBUF_COLOR_FORMAT_BGR)
        return 3;
    if (f == NVBUF_COLOR_FORMAT_RGBA || f == NVBUF_COLOR_FORMAT_BGRA ||
        f == NVBUF_COLOR_FORMAT_RGBx || f == NVBUF_COLOR_FORMAT_BGRx)
        return 4;
    return 0;
}
CP_INLINE int cp_clamp(int v, int lo, int hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}
CP_INLINE unsigned char cp_byte(float v)
{
    return (unsigned char)(v <= 0 ? 0 : v >= 255 ? 255 : v + 0.5f);
}
CP_INLINE int cp_full(NvBufSurfaceColorFormat f)
{
    return f == NVBUF_COLOR_FORMAT_NV12_ER || f == NVBUF_COLOR_FORMAT_NV12_709_ER;
}
CP_INLINE void cp_coeff(NvBufSurfaceColorFormat f, float *kr, float *kb)
{
    int bt709 = f == NVBUF_COLOR_FORMAT_NV12_709 || f == NVBUF_COLOR_FORMAT_NV12_709_ER;
    *kr = bt709 ? 0.2126f : 0.299f;
    *kb = bt709 ? 0.0722f : 0.114f;
}
/* raw_plane >= 0 selects Y or interleaved UV for lossless same-format NV12
 * scale/stitch. Otherwise sample RGBA, with crop-edge replication. */
CP_INLINE float cp_sample(const CompositeImage *s, NvBufSurfTransformRect r, int x, int y,
                          int channel, int raw_plane)
{
    x = cp_clamp(x, (int)r.left, (int)(r.left + r.width - 1));
    y = cp_clamp(y, (int)r.top, (int)(r.top + r.height - 1));
    if (raw_plane >= 0)
        return s->plane[raw_plane][(size_t)y * s->pitch[raw_plane] +
                                   (size_t)x * (raw_plane ? 2 : 1) + channel];
    NvBufSurfaceColorFormat f = s->format;
    if (cp_nv12(f)) {
        if (channel == 3)
            return 255;
        float kr, kb;
        cp_coeff(f, &kr, &kb);
        float yy = s->plane[0][(size_t)y * s->pitch[0] + x];
        const unsigned char *uv = s->plane[1] + (size_t)(y / 2) * s->pitch[1] + (x & ~1);
        float u = uv[0] - 128.0f, v = uv[1] - 128.0f;
        if (!cp_full(f)) {
            yy = (yy - 16) * (255.0f / 219);
            u *= 255.0f / 224;
            v *= 255.0f / 224;
        }
        float rr = yy + 2 * (1 - kr) * v, bb = yy + 2 * (1 - kb) * u;
        float value = channel == 0   ? rr
                      : channel == 2 ? bb
                                     : (yy - kr * rr - kb * bb) / (1 - kr - kb);
        return fminf(255, fmaxf(0, value));
    }
    const unsigned char *p = s->plane[0] + (size_t)y * s->pitch[0] + (size_t)x * cp_bpp(f);
    if (f == NVBUF_COLOR_FORMAT_GRAY8)
        return channel == 3 ? 255 : p[0];
    if (channel == 3)
        return f == NVBUF_COLOR_FORMAT_RGBA || f == NVBUF_COLOR_FORMAT_BGRA ? p[3] : 255;
    int swap =
        f == NVBUF_COLOR_FORMAT_BGRA || f == NVBUF_COLOR_FORMAT_BGRx || f == NVBUF_COLOR_FORMAT_BGR;
    return p[swap && channel != 1 ? 2 - channel : channel];
}
CP_INLINE float cp_weight(float x, int filter)
{
    x = fabsf(x);
    if (filter == NvBufSurfTransformInter_Algo1) { /* Keys cubic, a = -1/2 */
        if (x < 1)
            return (1.5f * x - 2.5f) * x * x + 1;
        if (x < 2)
            return ((-0.5f * x + 2.5f) * x - 4) * x + 2;
        return 0;
    }
    if (filter == NvBufSurfTransformInter_Algo3) { /* Lanczos, radius 3 */
        if (x < 0.00001f)
            return 1;
        if (x >= 3)
            return 0;
        float a = 3.14159265358979323846f * x;
        return sinf(a) * sinf(a / 3) / (a * a / 3);
    }
    return fmaxf(0, 1 - x);
}
CP_INLINE float cp_filter(const CompositeImage *s, NvBufSurfTransformRect r, unsigned dw,
                          unsigned dh, unsigned x, unsigned y, int c, int raw, int filter)
{
    if (filter == NvBufSurfTransformInter_Nearest || filter == NvBufSurfTransformInter_Default ||
        filter == NvBufSurfTransformInter_Algo4)
        return cp_sample(s, r, (int)(r.left + (uint64_t)x * r.width / dw),
                         (int)(r.top + (uint64_t)y * r.height / dh), c, raw);
    float scale_x = (float)r.width / dw, scale_y = (float)r.height / dh;
    float value = 0, total = 0;
    if (filter == NvBufSurfTransformInter_Algo2) { /* area (supersampling) */
        float l = r.left + x * scale_x, t = r.top + y * scale_y;
        float right = r.left + (x + 1) * scale_x, bottom = r.top + (y + 1) * scale_y;
        for (int yy = (int)floorf(t); yy < (int)ceilf(bottom); ++yy)
            for (int xx = (int)floorf(l); xx < (int)ceilf(right); ++xx) {
                float w =
                    (fminf(right, xx + 1) - fmaxf(l, xx)) * (fminf(bottom, yy + 1) - fmaxf(t, yy));
                value += w * cp_sample(s, r, xx, yy, c, raw);
                total += w;
            }
    }
    else {
        float fx = r.left + (x + 0.5f) * scale_x - 0.5f, fy = r.top + (y + 0.5f) * scale_y - 0.5f;
        int radius = filter == NvBufSurfTransformInter_Algo1   ? 2
                     : filter == NvBufSurfTransformInter_Algo3 ? 3
                                                               : 1;
        int ix = (int)floorf(fx), iy = (int)floorf(fy);
        for (int yy = iy - radius + 1; yy <= iy + radius; ++yy)
            for (int xx = ix - radius + 1; xx <= ix + radius; ++xx) {
                float w = cp_weight(fx - xx, filter) * cp_weight(fy - yy, filter);
                value += w * cp_sample(s, r, xx, yy, c, raw);
                total += w;
            }
    }
    return total != 0 ? value / total : 0;
}
CP_INLINE float cp_channel(const CompositeJob *j, unsigned x, unsigned y, int c)
{
    return cp_filter(&j->src, j->sr, j->dr.width, j->dr.height, x, y, c, -1, j->filter);
}
CP_INLINE float cp_blended(const CompositeJob *j, unsigned x, unsigned y, int c)
{
    float bg;
    if (j->has_color_bg)
        bg = j->color_bg[c];
    else {
        const CompositeImage *image = j->background.plane[0] ? &j->background : &j->dst;
        NvBufSurfTransformRect one = {
            .top = j->dr.top + y, .left = j->dr.left + x, .width = 1, .height = 1};
        bg = cp_sample(image, one, (int)one.left, (int)one.top, c, -1);
    }
    return cp_channel(j, x, y, c) * j->alpha + bg * (1.0f - j->alpha);
}
CP_INLINE void cp_pixel(const CompositeJob *j, unsigned x, unsigned y)
{
    unsigned dx = j->dr.left + x, dy = j->dr.top + y;
    unsigned char *p =
        j->dst.plane[0] + (size_t)dy * j->dst.pitch[0] + (size_t)dx * cp_bpp(j->dst.format);
    if (j->blend && j->alpha < 1.0f) {
        /* Scalar per-input alpha blends the scaled source over the existing
         * destination. A zero alpha leaves all channels and padding alone. */
        if (j->alpha <= 0.0f && !j->has_color_bg)
            return;
        float out[4];
        for (int c = 0; c < 4; ++c)
            out[c] = cp_blended(j, x, y, c);
        if (j->dst.format == NVBUF_COLOR_FORMAT_GRAY8) {
            *p = cp_byte(0.299f * out[0] + 0.587f * out[1] + 0.114f * out[2]);
        }
        else if (cp_nv12(j->dst.format)) {
            float kr, kb;
            cp_coeff(j->dst.format, &kr, &kb);
            float yy = kr * out[0] + (1 - kr - kb) * out[1] + kb * out[2];
            *p = cp_byte(cp_full(j->dst.format) ? yy : 16 + yy * 219 / 255);
            if (((dx | dy) & 1) == 0) {
                float rgb[3] = {0};
                for (unsigned yy2 = y; yy2 < y + 2; ++yy2)
                    for (unsigned xx = x; xx < x + 2; ++xx)
                        for (int c = 0; c < 3; ++c)
                            rgb[c] += cp_blended(j, xx, yy2, c) * 0.25f;
                float l = kr * rgb[0] + (1 - kr - kb) * rgb[1] + kb * rgb[2];
                float scale = cp_full(j->dst.format) ? 1 : 224.0f / 255;
                unsigned char *uv = j->dst.plane[1] + (size_t)(dy / 2) * j->dst.pitch[1] + dx;
                uv[0] = cp_byte(128 + (rgb[2] - l) / (2 * (1 - kb)) * scale);
                uv[1] = cp_byte(128 + (rgb[0] - l) / (2 * (1 - kr)) * scale);
            }
        }
        else {
            int swap = j->dst.format == NVBUF_COLOR_FORMAT_BGRA ||
                       j->dst.format == NVBUF_COLOR_FORMAT_BGRx ||
                       j->dst.format == NVBUF_COLOR_FORMAT_BGR;
            p[swap ? 2 : 0] = cp_byte(out[0]);
            p[1] = cp_byte(out[1]);
            p[swap ? 0 : 2] = cp_byte(out[2]);
            if (cp_bpp(j->dst.format) == 4)
                p[3] = j->dst.format == NVBUF_COLOR_FORMAT_RGBA ||
                               j->dst.format == NVBUF_COLOR_FORMAT_BGRA
                           ? cp_byte(out[3])
                           : 255;
        }
        return;
    }
    if (cp_nv12(j->src.format) && j->src.format == j->dst.format) {
        *p = cp_byte(cp_filter(&j->src, j->sr, j->dr.width, j->dr.height, x, y, 0, 0, j->filter));
        if (((dx | dy) & 1) == 0) {
            NvBufSurfTransformRect r = j->sr;
            r.left /= 2;
            r.top /= 2;
            r.width /= 2;
            r.height /= 2;
            unsigned char *uv = j->dst.plane[1] + (size_t)(dy / 2) * j->dst.pitch[1] + dx;
            for (int c = 0; c < 2; ++c)
                uv[c] = cp_byte(cp_filter(&j->src, r, j->dr.width / 2, j->dr.height / 2, x / 2,
                                          y / 2, c, 1, j->filter));
        }
        return;
    }
    float r = cp_channel(j, x, y, 0), g = cp_channel(j, x, y, 1), b = cp_channel(j, x, y, 2);
    if (cp_nv12(j->dst.format)) {
        float kr, kb;
        cp_coeff(j->dst.format, &kr, &kb);
        float yy = kr * r + (1 - kr - kb) * g + kb * b;
        *p = cp_byte(cp_full(j->dst.format) ? yy : 16 + yy * 219 / 255);
        if (((dx | dy) & 1) == 0) {
            /* A chroma sample represents the full 2x2 destination block. */
            float ar = 0, ag = 0, ab = 0;
            for (unsigned yy2 = y; yy2 < y + 2; ++yy2)
                for (unsigned xx = x; xx < x + 2; ++xx) {
                    ar += cp_channel(j, xx, yy2, 0);
                    ag += cp_channel(j, xx, yy2, 1);
                    ab += cp_channel(j, xx, yy2, 2);
                }
            ar /= 4;
            ag /= 4;
            ab /= 4;
            float l = kr * ar + (1 - kr - kb) * ag + kb * ab,
                  scale = cp_full(j->dst.format) ? 1 : 224.0f / 255;
            unsigned char *uv = j->dst.plane[1] + (size_t)(dy / 2) * j->dst.pitch[1] + dx;
            uv[0] = cp_byte(128 + (ab - l) / (2 * (1 - kb)) * scale);
            uv[1] = cp_byte(128 + (ar - l) / (2 * (1 - kr)) * scale);
        }
    }
    else if (j->dst.format == NVBUF_COLOR_FORMAT_GRAY8)
        *p = cp_byte(0.299f * r + 0.587f * g + 0.114f * b);
    else {
        int swap = j->dst.format == NVBUF_COLOR_FORMAT_BGRA ||
                   j->dst.format == NVBUF_COLOR_FORMAT_BGRx ||
                   j->dst.format == NVBUF_COLOR_FORMAT_BGR;
        p[swap ? 2 : 0] = cp_byte(r);
        p[1] = cp_byte(g);
        p[swap ? 0 : 2] = cp_byte(b);
        if (cp_bpp(j->dst.format) == 4)
            p[3] =
                j->dst.format == NVBUF_COLOR_FORMAT_RGBA || j->dst.format == NVBUF_COLOR_FORMAT_BGRA
                    ? cp_byte(cp_channel(j, x, y, 3))
                    : 255;
    }
}
#ifdef __cplusplus
extern "C" {
#endif
int nvbst_composite_hip(CompositeJob *jobs, unsigned n, int gpu, void *stream);
NvBufSurfTransform_Error nvbst_multi_composite(NvBufSurface **src, NvBufSurface *dst,
                                               NvBufSurfTransformCompositeBlendParamsEx *params);
#ifdef __cplusplus
}
#endif
#endif
