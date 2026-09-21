/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_SEGVISUAL_HIP_H
#define GST_NV_SEGVISUAL_HIP_H

#include <gst/gst.h>
#include "nvbufsurface.h"

G_BEGIN_DECLS

gboolean gst_nv_segvisual_hip_available(void);
guint64 gst_nv_segvisual_hip_d2d_count(void);

/* Overlay a host class-map onto a CUDA_DEVICE RGBA surface. FALSE → host path. */
gboolean gst_nv_segvisual_hip_overlay(NvBufSurface *surf, const gint *class_map, guint mw, guint mh,
                                      guint8 alpha);

G_END_DECLS

#endif
