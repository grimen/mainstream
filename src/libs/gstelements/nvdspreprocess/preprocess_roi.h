/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* ROI clipping and clamping shared by the tensor and sequence paths. */
#ifndef NVDSPREPROCESS_ROI_H
#define NVDSPREPROCESS_ROI_H

#include "preprocess_cfg.h"

#include <cmath>
#include <cstdint>

/* The largest float not above v (0 <= v <= INT_MAX). Float holds every
 * integer only up to 2^24; rounding a clamped bound up could move it past
 * the frame edge. */
static inline float float_at_most(int64_t v)
{
    float f = (float)v;
    if ((int64_t)f > v)
        f = std::nextafter(f, 0.f);
    return f;
}

/* Clamp one axis of a ROI to [0, extent) in double, which holds every float
 * input and every int extent exactly (float arithmetic does not above 2^24).
 * Returns integer pos and len with 0 <= pos, len >= 1 and
 * pos + len <= extent. A NaN pos reads as 0. */
static inline void clamp_span(double pos, double len, int extent, float *out_pos, float *out_len)
{
    const double e = (double)extent;
    if (!(pos >= 0.0))
        pos = 0.0;
    if (pos >= e)
        pos = e - 1.0;
    if (pos + len > e)
        len = e - pos;
    if (!(len >= 1.0))
        len = 1.0;
    /* Either pos + len <= e (up to a double rounding far below 1, which the
     * integer floor absorbs), or len was set to e - pos, or len was raised
     * to 1 with pos < e: in each case trunc(pos) + trunc(len) <= e. */
    const int64_t ipos = (int64_t)pos;
    const int64_t ilen = (int64_t)len;
    /* Rounding both down keeps the sum <= e; len stays >= 1. */
    *out_pos = float_at_most(ipos);
    *out_len = float_at_most(ilen);
}

/* fw and fh are input frame extents, already checked to be at least 1. On
 * return left, top, width and height are integers with left + width <= fw and
 * top + height <= fh exactly, so the sampler reads only frame pixels. A
 * zero-area (or NaN) box is the whole frame. */
static inline void clamp_roi(NvDsPreprocessRoi *r, int fw, int fh)
{
    double left = r->left, top = r->top, width = r->width, height = r->height;
    if (!(width > 0.0) || !(height > 0.0)) {
        left = 0.0;
        top = 0.0;
        width = (double)fw;
        height = (double)fh;
    }
    /* The sampler uses integer pixels. Publish that same rectangle so tensor
     * scale/pad metadata describes the pixels actually read. */
    clamp_span(left, width, fw, &r->left, &r->width);
    clamp_span(top, height, fh, &r->top, &r->height);
}

/* gstnvdspreprocess.cpp clips a configured ROI that runs past the frame:
 * width = frame width - left, height = frame height - top. */
static inline NvDsPreprocessRoi clip_config_roi(NvDsPreprocessRoi r, int fw, int fh)
{
    if (r.left + r.width > (float)fw)
        r.width = (float)fw - r.left;
    if (r.top + r.height > (float)fh)
        r.height = (float)fh - r.top;
    return r;
}

#endif
