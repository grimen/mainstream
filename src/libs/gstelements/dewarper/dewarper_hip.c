/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "dewarper_hip.h"

#ifndef MAINSTREAM_HAVE_HIP
gboolean gst_nv_dewarper_hip_available(void)
{
    return FALSE;
}

gboolean gst_nv_dewarper_hip_bind(guint gpu_id)
{
    (void)gpu_id;
    return FALSE;
}

guint64 gst_nv_dewarper_hip_hits(void)
{
    return 0;
}

gboolean gst_nv_dewarper_hip_remap(NvBufSurface *src, guint src_idx, NvBufSurface *dst,
                                   guint dst_idx, const DewarpJob *job)
{
    (void)src;
    (void)src_idx;
    (void)dst;
    (void)dst_idx;
    (void)job;
    return FALSE;
}

gboolean gst_nv_dewarper_hip_scale(NvBufSurface *src, guint src_idx, NvBufSurface *dst,
                                   guint dst_idx)
{
    (void)src;
    (void)src_idx;
    (void)dst;
    (void)dst_idx;
    return FALSE;
}
#endif
