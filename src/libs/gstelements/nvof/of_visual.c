/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * HSV color-wheel from NvDsOpticalFlowMeta (DS gst-nvofvisual: hue=angle,
 * value=magnitude, saturation=255).
 */
#include "of_visual.h"

#include "of_cpu.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static void hsv_to_rgb(float h, float s, float v, uint8_t *r, uint8_t *g, uint8_t *b)
{
    float c, x, m, rp, gp, bp;
    int hi;
    if (h < 0.f)
        h += 360.f;
    if (h >= 360.f)
        h -= 360.f;
    c = v * s;
    hi = (int)(h / 60.f);
    x = c * (1.f - fabsf(fmodf(h / 60.f, 2.f) - 1.f));
    m = v - c;
    rp = gp = bp = 0.f;
    switch (hi) {
        case 0:
            rp = c;
            gp = x;
            break;
        case 1:
            rp = x;
            gp = c;
            break;
        case 2:
            gp = c;
            bp = x;
            break;
        case 3:
            gp = x;
            bp = c;
            break;
        case 4:
            rp = x;
            bp = c;
            break;
        default:
            rp = c;
            bp = x;
            break;
    }
    *r = (uint8_t)((rp + m) * 255.f + 0.5f);
    *g = (uint8_t)((gp + m) * 255.f + 0.5f);
    *b = (uint8_t)((bp + m) * 255.f + 0.5f);
}

/* Block from the published grid: width/cols when that divides the frame.
 * A 2px meta therefore paints column 1 at x=2, not x=4. */
static int of_visual_block(const NvDsOpticalFlowMeta *of, int w)
{
    int cols;
    if (!of || of->cols == 0 || w <= 0)
        return OF_GRID_PX;
    cols = (int)of->cols;
    if (cols > 0 && w % cols == 0) {
        int block = w / cols;
        if (block > 0)
            return block;
    }
    return OF_GRID_PX;
}

void of_visual_rgba(const NvDsOpticalFlowMeta *of, uint8_t *rgba, int w, int h, int pitch)
{
    int x, y, block;
    const NvOFFlowVector *mv;
    if (!rgba || w <= 0 || h <= 0)
        return;
    if (!of || !of->data || of->cols == 0 || of->rows == 0) {
        for (y = 0; y < h; y++)
            memset(rgba + y * pitch, 0, (size_t)w * 4u);
        return;
    }
    block = of_visual_block(of, w);
    mv = (const NvOFFlowVector *)of->data;
    for (y = 0; y < h; y++) {
        uint8_t *row = rgba + y * pitch;
        unsigned gy = (unsigned)(y / block);
        if (gy >= of->rows)
            gy = of->rows - 1;
        for (x = 0; x < w; x++) {
            unsigned gx = (unsigned)(x / block);
            const NvOFFlowVector *v;
            float fx, fy, mag, ang, vv;
            uint8_t r, g, b;
            if (gx >= of->cols)
                gx = of->cols - 1;
            v = &mv[gy * of->cols + gx];
            fx = (float)v->flowx / OF_S105_SCALE;
            fy = (float)v->flowy / OF_S105_SCALE;
            mag = hypotf(fx, fy);
            ang = atan2f(-fy, fx) * (float)(180.0 / M_PI);
            vv = mag / 16.f;
            if (vv > 1.f)
                vv = 1.f;
            hsv_to_rgb(ang, 1.f, vv, &r, &g, &b);
            row[x * 4 + 0] = r;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = b;
            row[x * 4 + 3] = 255;
        }
    }
}
