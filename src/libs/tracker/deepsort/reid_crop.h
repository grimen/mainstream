/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* CPU crop helpers for DeepSORT ReID (histogram + MIGraphX CHW). */
#ifndef MAINSTREAM_REID_CROP_H
#define MAINSTREAM_REID_CROP_H

#include "nvbufsurface.h"
#include "nvdstracker.h"

#include <cmath>
#include <cstdint>
#include <cstring>

inline const NvBufSurfaceParams *reid_first_buf(const NvMOTFrame *frame)
{
    if (!frame || !frame->numBuffers || !frame->bufferList || !frame->bufferList[0])
        return nullptr;
    return frame->bufferList[0];
}

inline const uint8_t *reid_base(const NvBufSurfaceParams *p)
{
    if (!p)
        return nullptr;
    if (p->mappedAddr.addr[0])
        return static_cast<const uint8_t *>(p->mappedAddr.addr[0]);
    return static_cast<const uint8_t *>(p->dataPtr);
}

inline bool reid_clip(const NvBufSurfaceParams *p, const NvMOTRect &bb, int *x0, int *y0, int *x1,
                      int *y1)
{
    if (!p || p->width == 0 || p->height == 0)
        return false;
    int w = (int)p->width, h = (int)p->height;
    *x0 = (int)std::floor(bb.x);
    *y0 = (int)std::floor(bb.y);
    *x1 = (int)std::ceil(bb.x + bb.width);
    *y1 = (int)std::ceil(bb.y + bb.height);
    if (*x0 < 0)
        *x0 = 0;
    if (*y0 < 0)
        *y0 = 0;
    if (*x1 > w)
        *x1 = w;
    if (*y1 > h)
        *y1 = h;
    return *x1 > *x0 && *y1 > *y0;
}

inline bool reid_sample_rgb(const NvBufSurfaceParams *p, int x, int y, float *r, float *g, float *b)
{
    const uint8_t *base = reid_base(p);
    if (!base || x < 0 || y < 0 || x >= (int)p->width || y >= (int)p->height)
        return false;
    NvBufSurfaceColorFormat fmt = p->colorFormat;
    uint32_t pitch0 = p->planeParams.pitch[0] ? p->planeParams.pitch[0] : p->pitch;
    if (!pitch0)
        pitch0 = p->width * 4u;
    if (fmt == NVBUF_COLOR_FORMAT_RGBA || fmt == NVBUF_COLOR_FORMAT_RGBx) {
        const uint8_t *px = base + (size_t)y * pitch0 + (size_t)x * 4u;
        *r = px[0];
        *g = px[1];
        *b = px[2];
        return true;
    }
    if (fmt == NVBUF_COLOR_FORMAT_BGRA || fmt == NVBUF_COLOR_FORMAT_BGRx) {
        const uint8_t *px = base + (size_t)y * pitch0 + (size_t)x * 4u;
        *b = px[0];
        *g = px[1];
        *r = px[2];
        return true;
    }
    if (fmt == NVBUF_COLOR_FORMAT_RGB) {
        const uint8_t *px = base + (size_t)y * pitch0 + (size_t)x * 3u;
        *r = px[0];
        *g = px[1];
        *b = px[2];
        return true;
    }
    if (fmt == NVBUF_COLOR_FORMAT_BGR) {
        const uint8_t *px = base + (size_t)y * pitch0 + (size_t)x * 3u;
        *b = px[0];
        *g = px[1];
        *r = px[2];
        return true;
    }
    if (fmt == NVBUF_COLOR_FORMAT_GRAY8) {
        float yv = base[(size_t)y * pitch0 + (size_t)x];
        *r = *g = *b = yv;
        return true;
    }
    if (fmt == NVBUF_COLOR_FORMAT_NV12 || fmt == NVBUF_COLOR_FORMAT_NV12_ER) {
        const uint8_t *uv = static_cast<const uint8_t *>(p->mappedAddr.addr[1]);
        if (!uv) {
            uint32_t off = p->planeParams.offset[1] ? p->planeParams.offset[1] : pitch0 * p->height;
            uv = base + off;
        }
        uint32_t pitch1 = p->planeParams.pitch[1] ? p->planeParams.pitch[1] : pitch0;
        float Y = base[(size_t)y * pitch0 + (size_t)x];
        const uint8_t *c = uv + (size_t)(y / 2) * pitch1 + (size_t)(x / 2) * 2u;
        float U = (float)c[0] - 128.f, V = (float)c[1] - 128.f;
        *r = Y + 1.402f * V;
        *g = Y - 0.344f * U - 0.714f * V;
        *b = Y + 1.772f * U;
        auto cl = [](float v) { return v < 0.f ? 0.f : (v > 255.f ? 255.f : v); };
        *r = cl(*r);
        *g = cl(*g);
        *b = cl(*b);
        return true;
    }
    return false;
}

enum { REID_HIST_BINS = 8, REID_HIST_DIM = REID_HIST_BINS };

/* HSV hue bin. Solid red vs solid blue land in different bins (cosine ~0). */
inline int reid_hue_bin(float r, float g, float b)
{
    float mx = r, mn = r;
    if (g > mx)
        mx = g;
    if (b > mx)
        mx = b;
    if (g < mn)
        mn = g;
    if (b < mn)
        mn = b;
    float c = mx - mn;
    if (c < 1.f)
        return 0;
    float h;
    if (r >= g && r >= b)
        h = 60.f * (g - b) / c;
    else if (g >= b)
        h = 60.f * (b - r) / c + 120.f;
    else
        h = 60.f * (r - g) / c + 240.f;
    if (h < 0.f)
        h += 360.f;
    int k = (int)(h * (float)REID_HIST_BINS / 360.f);
    if (k < 0)
        k = 0;
    if (k >= REID_HIST_BINS)
        k = REID_HIST_BINS - 1;
    return k;
}

inline void reid_l2norm(float *v, int n)
{
    float s = 0.f;
    for (int i = 0; i < n; i++)
        s += v[i] * v[i];
    s = std::sqrt(s);
    if (s < 1e-12f)
        return;
    for (int i = 0; i < n; i++)
        v[i] /= s;
}

inline float reid_dot(const float *a, const float *b, int n)
{
    float s = 0.f;
    for (int i = 0; i < n; i++)
        s += a[i] * b[i];
    return s;
}

inline bool reid_hist_extract(const NvMOTFrame *frame, const NvMOTRect &bb, float *out)
{
    const NvBufSurfaceParams *p = reid_first_buf(frame);
    int x0, y0, x1, y1;
    if (!p || !out || !reid_clip(p, bb, &x0, &y0, &x1, &y1))
        return false;
    float hist[REID_HIST_DIM];
    memset(hist, 0, sizeof hist);
    int n = 0;
    int step = 1;
    if ((x1 - x0) * (y1 - y0) > 64 * 64)
        step = 2;
    for (int y = y0; y < y1; y += step) {
        for (int x = x0; x < x1; x += step) {
            float r, g, b;
            if (!reid_sample_rgb(p, x, y, &r, &g, &b))
                continue;
            hist[reid_hue_bin(r, g, b)] += 1.f;
            n++;
        }
    }
    if (n == 0)
        return false;
    memcpy(out, hist, sizeof hist);
    reid_l2norm(out, REID_HIST_DIM);
    float mag = 0.f;
    for (int i = 0; i < REID_HIST_DIM; i++)
        mag += out[i] * out[i];
    return mag > 1e-8f;
}

inline bool reid_chw_extract(const NvMOTFrame *frame, const NvMOTRect &bb, int C, int H, int W,
                             float scale, const float *off, float *out)
{
    const NvBufSurfaceParams *p = reid_first_buf(frame);
    int x0, y0, x1, y1;
    if (!p || !out || C < 1 || H < 1 || W < 1 || !reid_clip(p, bb, &x0, &y0, &x1, &y1))
        return false;
    float o0 = off ? off[0] : 0.f, o1 = off ? off[1] : 0.f, o2 = off ? off[2] : 0.f;
    float sc = scale != 0.f ? scale : 1.f;
    int bw = x1 - x0, bh = y1 - y0;
    for (int oy = 0; oy < H; oy++) {
        int sy = y0 + (int)((oy + 0.5f) * (float)bh / (float)H);
        if (sy >= y1)
            sy = y1 - 1;
        for (int ox = 0; ox < W; ox++) {
            int sx = x0 + (int)((ox + 0.5f) * (float)bw / (float)W);
            if (sx >= x1)
                sx = x1 - 1;
            float r, g, b;
            if (!reid_sample_rgb(p, sx, sy, &r, &g, &b))
                r = g = b = 0.f;
            float ch[3] = {sc * (r - o0), sc * (g - o1), sc * (b - o2)};
            for (int c = 0; c < C && c < 3; c++)
                out[(size_t)c * H * W + (size_t)oy * W + (size_t)ox] = ch[c];
            for (int c = 3; c < C; c++)
                out[(size_t)c * H * W + (size_t)oy * W + (size_t)ox] = 0.f;
        }
    }
    return true;
}

#endif
