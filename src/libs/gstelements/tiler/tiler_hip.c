/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "tiler_hip.h"

#ifndef MAINSTREAM_HAVE_HIP
gboolean gst_nv_tiler_hip_available(void)
{
    return FALSE;
}

guint64 gst_nv_tiler_hip_h2d_count(void)
{
    return 0;
}

guint64 gst_nv_tiler_hip_d2d_count(void)
{
    return 0;
}

guint64 gst_nv_tiler_hip_launch_count(void)
{
    return 0;
}

guint64 gst_nv_tiler_hip_d2h_count(void)
{
    return 0;
}

gboolean gst_nv_tiler_hip_compose(NvBufSurface *src, const GstNvTilerPlacement *tiles, guint n,
                                  NvBufSurface *dst, GstVideoFrame *download)
{
    (void)src;
    (void)tiles;
    (void)n;
    (void)dst;
    (void)download;
    return FALSE;
}
#endif
