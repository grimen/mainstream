/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_TILER_HIP_H
#define GST_NV_TILER_HIP_H

#include <gst/gst.h>
#include "nvbufsurface.h"

G_BEGIN_DECLS

gboolean gst_nv_tiler_hip_available(void);
guint64 gst_nv_tiler_hip_h2d_count(void);
guint64 gst_nv_tiler_hip_d2d_count(void);

gboolean gst_nv_tiler_hip_clear(NvBufSurface *dst, guint dst_idx);

/* D2D nearest-neighbor scale of src[src_idx] into dst[dst_idx] at (ox,oy) sized tw×th.
 * Both surfaces must be CUDA_DEVICE. FALSE → host blit fallback. */
gboolean gst_nv_tiler_hip_tile(NvBufSurface *src, guint src_idx, NvBufSurface *dst, guint dst_idx,
                               gint ox, gint oy, gint tw, gint th);

G_END_DECLS

#endif
