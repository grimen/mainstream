/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVVIDEOCONVERT_CONVERT_H
#define GST_NVVIDEOCONVERT_CONVERT_H

#include <gst/video/video.h>
#include "gstnvvideoconvert.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Software convert/scale/crop/flip for the v1 format set (CPU CI + host fallback). */
gboolean gst_nv_convert_frame(const GstVideoFrame *in, GstVideoFrame *out,
                              const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                              gint interpolation, gint flip, gboolean allow_odd);

/* VA VPP path (optional). FALSE = not available / unsupported op → host fallback. */
gboolean gst_nv_vpp_available(void);
gboolean gst_nv_convert_frame_vpp(const GstVideoFrame *in, GstVideoFrame *out,
                                  const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                  gint interpolation, gint flip, gboolean allow_odd);

/* HIP path (optional). FALSE → VPP then host.
 * RGBA↔RGBA, RGBA→NV12, NV12→RGBA, NV12↔NV12, I420→RGBA, RGBA→I420,
 * I420↔NV12, I420→I420, BGRx/RGB/BGR/GRAY8 packed (host convert.c layouts);
 * flip-method 0–7.
 * Device scratch is size-keyed / grow-only: consecutive same-size frames
 * must not hipMalloc every call. GstVideoFrame planes are host-mapped in
 * this tree (no NvBufSurface HIP pointer on the mapped frame) — H2D/D2H
 * remain; do not invent zero-copy. */
typedef struct GstNvHipScratch GstNvHipScratch;
GstNvHipScratch *gst_nv_hip_scratch_new(void);
void gst_nv_hip_scratch_free(GstNvHipScratch *scratch);
/* hipMalloc calls that actually allocated (reuse does not increment). */
guint64 gst_nv_hip_malloc_count(void);
gboolean gst_nv_hip_available(void);
gboolean gst_nv_convert_frame_hip(const GstVideoFrame *in, GstVideoFrame *out,
                                  const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                  gint interpolation, gint flip, gboolean allow_odd);
gboolean gst_nv_convert_frame_hip_scratch(GstNvHipScratch *scratch, const GstVideoFrame *in,
                                          GstVideoFrame *out, const GstNvCrop *src_crop,
                                          const GstNvCrop *dst_crop, gint interpolation,
                                          gint flip, gboolean allow_odd);

#ifdef __cplusplus
}
#endif

#endif
