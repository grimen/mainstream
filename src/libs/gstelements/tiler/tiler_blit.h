/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_TILER_BLIT_H
#define GST_NV_TILER_BLIT_H

#include <gst/gst.h>
#include <gst/video/video.h>
#include "nvbufsurface.h"

G_BEGIN_DECLS

gboolean gst_nv_tiler_format_to_nvbuf(GstVideoFormat fmt, NvBufSurfaceColorFormat *out);
GstVideoFormat gst_nv_tiler_nvbuf_to_format(NvBufSurfaceColorFormat fmt);

/* qdata key "nvbufsurface" (same quark mux/convert peek). */
NvBufSurface *gst_nv_tiler_peek_surface(GstBuffer *buf);
void gst_nv_tiler_attach_surface(GstBuffer *buf, NvBufSurface *surf);
/* Makes buf a DeepStream NVMM buffer: its only memory is the NvBufSurface
 * descriptor, which takes over the caller's reference on surf (a shallow
 * copy of buf keeps the surface alive). The qdata is a non-owning alias.
 * On failure the reference is released and buf is unchanged. */
gboolean gst_nv_tiler_attach_descriptor(GstBuffer *buf, NvBufSurface *surf);

gboolean gst_nv_tiler_clear_frame(GstVideoFrame *dst);
gboolean gst_nv_tiler_blit_frame_tile(const GstVideoFrame *src, GstVideoFrame *dst, gint ox,
                                      gint oy, gint tw, gint th);
gboolean gst_nv_tiler_blit_surface_tile(NvBufSurface *src, guint src_idx, GstVideoFrame *dst,
                                        gint ox, gint oy, gint tw, gint th);

G_END_DECLS

#endif
