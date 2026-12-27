/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_MUX_BLIT_H
#define GST_NV_MUX_BLIT_H

#include <gst/video/video.h>
#include "nvbufsurface.h"

G_BEGIN_DECLS

gboolean gst_nv_mux_format_to_nvbuf(GstVideoFormat fmt, NvBufSurfaceColorFormat *out);
gboolean gst_nv_mux_blit_frame(const GstVideoFrame *src, NvBufSurface *dst, guint index,
                               gboolean enable_padding, guint interpolation_method);

/* Wrap an NvBufSurface as a GstVideoFilter-mappable buffer (host pixels +
 * GstVideoMeta). CUDA_DEVICE/VA surfaces stay on qdata key "nvbufsurface"
 * (same quark convert peeks). Takes ownership of surf on success. */
GstBuffer *gst_nv_wrap_surface_as_video(NvBufSurface *surf, GstVideoFormat fmt);
/* copy_host=FALSE: GstBuffer mapping exposes the NvBufSurface (HIP D2D). */
GstBuffer *gst_nv_wrap_surface_as_video_copy(NvBufSurface *surf, GstVideoFormat fmt,
                                             gboolean copy_host);
NvBufSurface *gst_nv_buffer_peek_surface(GstBuffer *buf);
gboolean gst_nv_buffer_attach_surface_metadata(GstBuffer *buf, NvBufSurface *surf,
                                               GstVideoFormat fmt);
/* Select the application-visible memory and refresh host pixels when requested.
 * The GstBuffer owns the surface until its final reference is released. */
gboolean gst_nv_buffer_attach_surface(GstBuffer *buf, NvBufSurface *surf, GstVideoFormat fmt,
                                      gboolean copy_host);
GstBuffer *gst_nv_buffer_surface_view(GstBuffer *buf);

/* TRUE for a device surface held in host memory (MAINSTREAM_CPU_NVMM_ALIAS). */
gboolean gst_nv_mux_surface_is_host_alias(NvBufSurface *surf);

/* Host blit of the first frame of src, a host alias, into dst[index]. */
gboolean gst_nv_mux_blit_surface(NvBufSurface *src, const GstVideoInfo *info, NvBufSurface *dst,
                                 guint index, gboolean enable_padding, guint interpolation_method);
gboolean gst_nv_buffer_surface_matches(GstBuffer *buf, guint batch, guint width, guint height,
                                       NvBufSurfaceColorFormat color, NvBufSurfaceMemType mem,
                                       guint gpu_id);

G_END_DECLS

#endif
