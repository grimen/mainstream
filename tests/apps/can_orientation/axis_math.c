// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include "axis_math.h"
#include <math.h>
#include <stddef.h>

double axis_orientation_deg(const uint8_t *luma, unsigned width, unsigned height, unsigned pitch)
{
    if (!luma || !width || !height || pitch < width)
        return NAN;
    double n = 0, sx = 0, sy = 0, sxx = 0, syy = 0, sxy = 0;
    for (unsigned y = 0; y < height; ++y) {
        for (unsigned x = 0; x < width; ++x) {
            if (luma[(size_t)y * pitch + x] >= 128)
                continue;
            n += 1;
            sx += x;
            sy += y;
            sxx += (double)x * x;
            syy += (double)y * y;
            sxy += (double)x * y;
        }
    }
    if (n < 2)
        return NAN;
    double xx = sxx / n - (sx / n) * (sx / n);
    double yy = syy / n - (sy / n) * (sy / n);
    double xy = sxy / n - (sx / n) * (sy / n);
    if (fabs(xx - yy) < 1e-9 && fabs(xy) < 1e-9)
        return NAN;
    double angle = 0.5 * atan2(2 * xy, xx - yy) * (180.0 / 3.14159265358979323846);
    if (angle < 0)
        angle += 180.0;
    return angle;
}
