/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_TILER_HIP_H
#define GST_NV_TILER_HIP_H

#include <gst/gst.h>
#include <gst/video/video.h>
#include "nvbufsurface.h"

G_BEGIN_DECLS

/* One batch slot drawn into the output rectangle (ox, oy, tw, th). */
typedef struct {
    guint slot;
    gint ox;
    gint oy;
    gint tw;
    gint th;
} GstNvTilerPlacement;

gboolean gst_nv_tiler_hip_available(void);
/* Pixel uploads made for a device compose (none: the input stays on the device). */
guint64 gst_nv_tiler_hip_h2d_count(void);
/* Tiles composed device to device. */
guint64 gst_nv_tiler_hip_d2d_count(void);
/* Compose kernel launches. */
guint64 gst_nv_tiler_hip_launch_count(void);
/* Output frames downloaded to host memory. */
guint64 gst_nv_tiler_hip_d2h_count(void);

/* Clears dst slot 0 to black, then nearest-neighbour scales every placement
 * of the CUDA_DEVICE batch src into it, in one kernel launch for up to 32
 * placements. dst is a linear CUDA_DEVICE surface of the output size and
 * format. With download set, the composed frame is then copied into that
 * host frame. Returns once the work is complete. FALSE on any failure;
 * the caller then decides whether the host blit may run instead. */
gboolean gst_nv_tiler_hip_compose(NvBufSurface *src, const GstNvTilerPlacement *tiles, guint n,
                                  NvBufSurface *dst, GstVideoFrame *download);

G_END_DECLS

#endif
