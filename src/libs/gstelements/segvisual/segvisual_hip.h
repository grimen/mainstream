/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_SEGVISUAL_HIP_H
#define GST_NV_SEGVISUAL_HIP_H

#include <gst/gst.h>
#include "nvbufsurface.h"
#include "nvll_osd_struct.h"

G_BEGIN_DECLS

gboolean gst_nv_segvisual_hip_available(void);
guint64 gst_nv_segvisual_hip_d2d_count(void);

/* Overlay host metadata onto a CUDA_DEVICE RGBA surface. FALSE means device processing failed. */
gboolean gst_nv_segvisual_hip_overlay(NvBufSurface *surf, guint index, const gint *class_map,
                                      guint mw, guint mh, guint8 alpha);
gboolean gst_nv_segvisual_hip_overlay_mask(NvBufSurface *surf, guint index,
                                           const NvOSD_MaskParams *mask,
                                           const NvOSD_RectParams *rect, gint class_id,
                                           guint8 alpha);

G_END_DECLS

#endif
