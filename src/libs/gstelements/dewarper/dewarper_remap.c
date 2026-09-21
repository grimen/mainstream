/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "dewarper_remap.h"

#include <string.h>

gboolean gst_nv_dewarper_remap_plane(const guint8 *src, guint8 *dst, const DewarpJob *job)
{
    int x, y;
    if (!src || !dst || !job || job->src_w <= 0 || job->src_h <= 0 || job->dst_w <= 0 ||
        job->dst_h <= 0)
        return FALSE;
    for (y = 0; y < job->dst_h; y++) {
        guint8 *row = dst + y * job->dst_pitch;
        for (x = 0; x < job->dst_w; x++)
            dewarp_pixel(src, row + x * 4, job, x, y);
    }
    return TRUE;
}

gboolean gst_nv_dewarper_scale_plane(const guint8 *src, int sw, int sh, int spitch, guint8 *dst,
                                     int dw, int dh, int dpitch, int address_mode)
{
    int x, y;
    if (!src || !dst || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0)
        return FALSE;
    for (y = 0; y < dh; y++) {
        float sy = ((float)y + 0.5f) * (float)sh / (float)dh - 0.5f;
        guint8 *row = dst + y * dpitch;
        for (x = 0; x < dw; x++) {
            float sx = ((float)x + 0.5f) * (float)sw / (float)dw - 0.5f;
            dewarp_bilinear(src, spitch, sw, sh, sx, sy, address_mode, row + x * 4);
        }
    }
    return TRUE;
}
