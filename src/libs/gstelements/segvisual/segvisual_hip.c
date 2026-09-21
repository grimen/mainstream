/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "segvisual_hip.h"

#ifndef MAINSTREAM_HAVE_HIP
gboolean gst_nv_segvisual_hip_available(void)
{
    return FALSE;
}

guint64 gst_nv_segvisual_hip_d2d_count(void)
{
    return 0;
}

gboolean gst_nv_segvisual_hip_overlay(NvBufSurface *surf, const gint *class_map, guint mw, guint mh,
                                      guint8 alpha)
{
    (void)surf;
    (void)class_map;
    (void)mw;
    (void)mh;
    (void)alpha;
    return FALSE;
}
#endif
