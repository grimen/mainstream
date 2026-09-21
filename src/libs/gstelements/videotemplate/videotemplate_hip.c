/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "videotemplate_hip.h"

#ifndef MAINSTREAM_HAVE_HIP
gboolean gst_nvdsvideotemplate_hip_available(void)
{
    return FALSE;
}

guint64 gst_nvdsvideotemplate_hip_hits(void)
{
    return 0;
}

gboolean gst_nvdsvideotemplate_hip_fill(NvBufSurface *surf, guint gpu_id, guint8 r, guint8 g,
                                        guint8 b, guint8 a)
{
    (void)surf;
    (void)gpu_id;
    (void)r;
    (void)g;
    (void)b;
    (void)a;
    return FALSE;
}
#endif
