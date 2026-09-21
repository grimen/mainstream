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

gboolean gst_nv_tiler_hip_clear(NvBufSurface *dst, guint dst_idx)
{
    (void)dst;
    (void)dst_idx;
    return FALSE;
}

gboolean gst_nv_tiler_hip_tile(NvBufSurface *src, guint src_idx, NvBufSurface *dst, guint dst_idx,
                               gint ox, gint oy, gint tw, gint th)
{
    (void)src;
    (void)src_idx;
    (void)dst;
    (void)dst_idx;
    (void)ox;
    (void)oy;
    (void)tw;
    (void)th;
    return FALSE;
}
#endif
