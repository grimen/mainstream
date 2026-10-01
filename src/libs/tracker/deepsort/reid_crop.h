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
#include <limits>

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
    if (!p || !x0 || !y0 || !x1 || !y1 || p->width == 0 || p->height == 0 ||
        p->width > static_cast<uint32_t>(std::numeric_limits<int>::max()) ||
        p->height > static_cast<uint32_t>(std::numeric_limits<int>::max()) || bb.width <= 0.f ||
        bb.height <= 0.f || !std::isfinite(bb.x) || !std::isfinite(bb.y) ||
        !std::isfinite(bb.width) || !std::isfinite(bb.height))
        return false;
    int w = (int)p->width, h = (int)p->height;
    // Add in double and clamp before integer conversion. Finite float inputs
    // can still overflow either float addition or an int conversion.
    auto bounded = [](double value, int limit) {
        return value <= 0.0 ? 0 : (value >= limit ? limit : static_cast<int>(value));
    };
    *x0 = bounded(std::floor(static_cast<double>(bb.x)), w);
    *y0 = bounded(std::floor(static_cast<double>(bb.y)), h);
    *x1 = bounded(std::ceil(static_cast<double>(bb.x) + bb.width), w);
    *y1 = bounded(std::ceil(static_cast<double>(bb.y) + bb.height), h);
    return *x1 > *x0 && *y1 > *y0;
}

/* Resolve a readable host plane only after its whole declared layout fits.
 * Separate mapped planes require their own byte extents. The caller remains
 * responsible for supplying host-readable pointers and truthful allocation sizes. */
inline const uint8_t *reid_plane(const NvBufSurfaceParams *p, unsigned plane, uint64_t offset,
                                 uint64_t pitch, uint64_t row_bytes, uint64_t rows)
{
    if (!rows || !row_bytes || pitch < row_bytes || pitch > UINT32_MAX || rows > UINT32_MAX)
        return nullptr;
    const uint64_t need = pitch * (rows - 1) + row_bytes;
    if (p->mappedAddr.addr[plane]) {
        uint64_t available = p->planeParams.psize[plane];
        if (p->dataSize) {
            if (offset > p->dataSize)
                return nullptr;
            const uint64_t remaining = p->dataSize - offset;
            if (!available && plane == 0 && p->planeParams.num_planes <= 1)
                available = remaining;
            else if (available > remaining)
                available = remaining;
        }
        return need <= available ? static_cast<const uint8_t *>(p->mappedAddr.addr[plane])
                                 : nullptr;
    }
    // Do not infer a contiguous allocation behind a separately mapped plane.
    if (p->mappedAddr.addr[0] || !p->dataPtr || offset > p->dataSize ||
        need > p->dataSize - offset ||
        (p->planeParams.psize[plane] && need > p->planeParams.psize[plane]))
        return nullptr;
    return static_cast<const uint8_t *>(p->dataPtr) + offset;
}

inline bool reid_sample_rgb(const NvBufSurfaceParams *p, int x, int y, float *r, float *g, float *b)
{
    if (!p || !r || !g || !b || x < 0 || y < 0 || static_cast<uint32_t>(x) >= p->width ||
        static_cast<uint32_t>(y) >= p->height)
        return false;
    const auto fmt = p->colorFormat;
    unsigned channels = 0;
    bool reverse = false;
    if (fmt == NVBUF_COLOR_FORMAT_RGBA || fmt == NVBUF_COLOR_FORMAT_RGBx)
        channels = 4;
    else if (fmt == NVBUF_COLOR_FORMAT_BGRA || fmt == NVBUF_COLOR_FORMAT_BGRx) {
        channels = 4;
        reverse = true;
    }
    else if (fmt == NVBUF_COLOR_FORMAT_RGB)
        channels = 3;
    else if (fmt == NVBUF_COLOR_FORMAT_BGR) {
        channels = 3;
        reverse = true;
    }
    else if (fmt == NVBUF_COLOR_FORMAT_GRAY8 || fmt == NVBUF_COLOR_FORMAT_NV12 ||
             fmt == NVBUF_COLOR_FORMAT_NV12_ER)
        channels = 1;
    else
        return false;
    const uint64_t row_bytes = uint64_t(p->width) * channels;
    const uint64_t pitch =
        p->planeParams.pitch[0] ? p->planeParams.pitch[0] : (p->pitch ? p->pitch : row_bytes);
    const auto *base = reid_plane(p, 0, p->planeParams.offset[0], pitch, row_bytes, p->height);
    if (!base)
        return false;
    const auto *px = base + uint64_t(y) * pitch + uint64_t(x) * channels;
    if (channels >= 3) {
        *r = px[reverse ? 2 : 0];
        *g = px[1];
        *b = px[reverse ? 0 : 2];
        return true;
    }
    if (fmt == NVBUF_COLOR_FORMAT_GRAY8) {
        *r = *g = *b = px[0];
        return true;
    }
    const uint64_t uv_row = ((uint64_t(p->width) + 1) / 2) * 2;
    const uint64_t uv_pitch = p->planeParams.pitch[1] ? p->planeParams.pitch[1] : pitch;
    const uint64_t uv_offset = p->planeParams.offset[1]
                                   ? p->planeParams.offset[1]
                                   : uint64_t(p->planeParams.offset[0]) + pitch * p->height;
    const auto *uv = reid_plane(p, 1, uv_offset, uv_pitch, uv_row, (uint64_t(p->height) + 1) / 2);
    if (!uv)
        return false;
    const auto *c = uv + uint64_t(y / 2) * uv_pitch + uint64_t(x / 2) * 2;
    const float Y = px[0], U = float(c[0]) - 128.f, V = float(c[1]) - 128.f;
    auto clamp = [](float v) { return v < 0.f ? 0.f : (v > 255.f ? 255.f : v); };
    *r = clamp(Y + 1.402f * V);
    *g = clamp(Y - 0.344f * U - 0.714f * V);
    *b = clamp(Y + 1.772f * U);
    return true;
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
    if (static_cast<uint64_t>(x1 - x0) * static_cast<uint64_t>(y1 - y0) > 64 * 64)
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
                return false;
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
