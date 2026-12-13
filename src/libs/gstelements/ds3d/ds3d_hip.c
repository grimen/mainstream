/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "ds3d_hip.h"

#ifndef MAINSTREAM_HAVE_HIP
gboolean gst_nvds3d_hip_available(void)
{
    return FALSE;
}

guint64 gst_nvds3d_hip_hits(void)
{
    return 0;
}

gboolean gst_nvds3d_hip_scale(float *xyz, size_t npoints, float scale, guint gpu_id)
{
    (void)xyz;
    (void)npoints;
    (void)scale;
    (void)gpu_id;
    return FALSE;
}

gboolean gst_nvds3d_hip_scale_device(float *points, size_t npoints, guint stride, float scale,
                                     gint dev_id)
{
    (void)points;
    (void)npoints;
    (void)stride;
    (void)scale;
    (void)dev_id;
    return FALSE;
}
#endif
