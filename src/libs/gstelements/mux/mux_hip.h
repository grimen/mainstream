/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NV_MUX_HIP_H
#define GST_NV_MUX_HIP_H

#include <gst/gst.h>
#include <gst/video/video.h>
#include "nvbufsurface.h"

G_BEGIN_DECLS

gboolean gst_nv_mux_hip_available(void);
guint64 gst_nv_mux_hip_h2d_count(void);
guint64 gst_nv_mux_hip_d2h_count(void);
guint64 gst_nv_mux_hip_compose_gpu0_count(void);
guint64 gst_nv_mux_hip_batch_sync_count(void);

/* CUDA_DEVICE NvBufSurface on qdata "nvbufsurface" (convert peek). */
NvBufSurface *gst_nv_mux_buffer_device_surface(GstBuffer *buf);

/* Scale/copy in into dest[index] on GPU. D2D when in already has a
 * CUDA_DEVICE surface; H2D only for host-mapped inputs. Does not
 * NvBufSurfaceMap dest. FALSE → host blit fallback. */
gboolean gst_nv_mux_hip_compose_frame(GstBuffer *in, const GstVideoInfo *in_info, NvBufSurface *dst,
                                      guint index, gboolean enable_padding,
                                      guint interpolation_method);
/* Device composition submits to the HIP legacy default stream. Synchronous
 * calls and the deferred completion helper finish those writes; unrelated
 * nonblocking inference streams are not part of that completion contract. */
gboolean gst_nv_mux_hip_compose_frame_async(GstBuffer *in, const GstVideoInfo *in_info,
                                            NvBufSurface *dst, guint index,
                                            gboolean enable_padding, guint interpolation_method);
gboolean gst_nv_mux_hip_synchronize(NvBufSurface *dst);

G_END_DECLS

#endif
