/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVVIDEOTESTSRC_PATTERNS_HIP_H
#define GST_NVVIDEOTESTSRC_PATTERNS_HIP_H

#include <gst/gst.h>
#include "nvbufsurface.h"

G_BEGIN_DECLS

gboolean gst_nv_videotestsrc_hip_available(void);
guint64 gst_nv_videotestsrc_hip_hits(void);

/* Fill a CUDA_DEVICE slot in-place. FALSE → host fill. */
gboolean gst_nv_videotestsrc_hip_fill(NvBufSurface *surf, guint idx, gint pattern, guint frame,
                                      gint hspeed);

G_END_DECLS

#endif
