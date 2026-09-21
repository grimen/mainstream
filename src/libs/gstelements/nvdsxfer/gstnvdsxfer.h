/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVDSXFER_H
#define GST_NVDSXFER_H

#include <gst/gst.h>
#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include "nvbufsurface.h"

G_BEGIN_DECLS

#define GST_TYPE_NVDSXFER (gst_nvdsxfer_get_type())
G_DECLARE_FINAL_TYPE(GstNvDsXfer, gst_nvdsxfer, GST, NVDSXFER, GstBaseTransform)

gboolean gst_nvdsxfer_register(GstPlugin *plugin);

gboolean gst_nv_xfer_hip_available(void);
int gst_nv_xfer_hip_device_count(void);
guint64 gst_nv_xfer_d2d_count(void);
guint64 gst_nv_xfer_peer_count(void);
guint64 gst_nv_xfer_h2d_count(void);
guint64 gst_nv_xfer_d2h_count(void);

gboolean gst_nv_xfer_copy_surface(NvBufSurface *src, NvBufSurface *dst, gint p2p_gpu_id);

NvBufSurface *gst_nv_xfer_peek_surface(GstBuffer *buf);
void gst_nv_xfer_attach_surface(GstBuffer *buf, NvBufSurface *surf);

G_END_DECLS

#endif
