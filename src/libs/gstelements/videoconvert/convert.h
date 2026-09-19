/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVVIDEOCONVERT_CONVERT_H
#define GST_NVVIDEOCONVERT_CONVERT_H

#include <gst/video/video.h>
#include "gstnvvideoconvert.h"

/* Software convert/scale/crop/flip for the v1 format set (CPU CI + host fallback). */
gboolean gst_nv_convert_frame(const GstVideoFrame *in, GstVideoFrame *out,
                              const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                              gint interpolation, gint flip, gboolean allow_odd);

/* VA VPP path (optional). FALSE = not available / unsupported op → host fallback. */
gboolean gst_nv_vpp_available(void);
gboolean gst_nv_convert_frame_vpp(const GstVideoFrame *in, GstVideoFrame *out,
                                  const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                  gint interpolation, gint flip, gboolean allow_odd);

#endif
