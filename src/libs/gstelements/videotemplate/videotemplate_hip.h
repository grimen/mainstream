/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVDSVIDEOTEMPLATE_HIP_H
#define GST_NVDSVIDEOTEMPLATE_HIP_H

#include <gst/gst.h>
#include "nvbufsurface.h"

G_BEGIN_DECLS

gboolean gst_nvdsvideotemplate_hip_available(void);
guint64 gst_nvdsvideotemplate_hip_hits(void);

/* D2D RGBA fill of CUDA_DEVICE NvBufSurface. FALSE → no HIP / wrong mem. */
gboolean gst_nvdsvideotemplate_hip_fill(NvBufSurface *surf, guint gpu_id, guint8 r, guint8 g,
                                        guint8 b, guint8 a);

G_END_DECLS

#endif
