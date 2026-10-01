/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "blender_hip.h"

#ifndef MAINSTREAM_HAVE_HIP
gboolean gst_nv_blender_hip_available(void)
{
    return FALSE;
}

guint64 gst_nv_blender_hip_d2d_count(void)
{
    return 0;
}

gboolean gst_nv_blender_hip_blend(NvBufSurface *a, NvBufSurface *b, guint8 *dst_host,
                                  gint dst_pitch, gint w, gint h, guint8 alpha, guint gpu_id)
{
    (void)a;
    (void)b;
    (void)dst_host;
    (void)dst_pitch;
    (void)w;
    (void)h;
    (void)alpha;
    (void)gpu_id;
    return FALSE;
}
#endif
