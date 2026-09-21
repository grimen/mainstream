/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_MUX_BLIT_H
#define GST_NV_MUX_BLIT_H

#include <gst/video/video.h>
#include "nvbufsurface.h"

gboolean gst_nv_mux_format_to_nvbuf(GstVideoFormat fmt, NvBufSurfaceColorFormat *out);
gboolean gst_nv_mux_blit_frame(const GstVideoFrame *src, NvBufSurface *dst, guint index);

/* Wrap an NvBufSurface as a GstVideoFilter-mappable buffer (host pixels +
 * GstVideoMeta). CUDA_DEVICE/VA surfaces stay on qdata key "nvbufsurface"
 * (same quark convert peeks). Takes ownership of surf on success. */
GstBuffer *gst_nv_wrap_surface_as_video(NvBufSurface *surf, GstVideoFormat fmt);
NvBufSurface *gst_nv_buffer_peek_surface(GstBuffer *buf);

#endif
