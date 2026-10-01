/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_BLENDER_HIP_H
#define GST_NV_BLENDER_HIP_H

#include <gst/gst.h>
#include "nvbufsurface.h"

G_BEGIN_DECLS

gboolean gst_nv_blender_hip_available(void);
guint64 gst_nv_blender_hip_d2d_count(void);

/* Blend two CUDA_DEVICE RGBA slots on gpu_id into dst_host (pitch-linear).
 * FALSE means no valid output was produced. */
gboolean gst_nv_blender_hip_blend(NvBufSurface *a, NvBufSurface *b, guint8 *dst_host,
                                  gint dst_pitch, gint w, gint h, guint8 alpha, guint gpu_id);

G_END_DECLS

#endif
