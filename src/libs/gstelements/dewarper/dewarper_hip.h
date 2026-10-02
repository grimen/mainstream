/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef DEWARPER_HIP_H
#define DEWARPER_HIP_H

#include <gst/gst.h>
#include "nvbufsurface.h"
#include "dewarper_proj.h"

G_BEGIN_DECLS

gboolean gst_nv_dewarper_hip_available(void);
gboolean gst_nv_dewarper_hip_bind(guint gpu_id);
guint64 gst_nv_dewarper_hip_hits(void);

gboolean gst_nv_dewarper_hip_remap(NvBufSurface *src, guint src_idx, NvBufSurface *dst,
                                   guint dst_idx, const DewarpJob *job);
gboolean gst_nv_dewarper_hip_scale(NvBufSurface *src, guint src_idx, NvBufSurface *dst,
                                   guint dst_idx);

G_END_DECLS

#endif
