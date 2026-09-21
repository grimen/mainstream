/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "patterns_hip.h"

#ifndef MAINSTREAM_HAVE_HIP
gboolean gst_nv_videotestsrc_hip_available(void)
{
    return FALSE;
}

guint64 gst_nv_videotestsrc_hip_hits(void)
{
    return 0;
}

gboolean gst_nv_videotestsrc_hip_fill(NvBufSurface *surf, guint idx, gint pattern, guint frame,
                                      gint hspeed)
{
    (void)surf;
    (void)idx;
    (void)pattern;
    (void)frame;
    (void)hspeed;
    return FALSE;
}
#endif
