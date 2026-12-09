/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVVIDEOCONVERT_CONVERT_H
#define GST_NVVIDEOCONVERT_CONVERT_H

#include <gst/video/video.h>
#include "gstnvvideoconvert.h"
#include "nvbufsurface.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Software convert/scale/crop/flip for the v1 format set (CPU CI + host fallback). */
void gst_nv_clamp_crop(GstNvCrop *crop, gint width, gint height, gboolean allow_odd);
gboolean gst_nv_convert_frame(const GstVideoFrame *in, GstVideoFrame *out,
                              const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                              gint interpolation, gint flip, gboolean allow_odd);

/* VA VPP path (optional). FALSE = not available / unsupported op → host fallback. */
gboolean gst_nv_vpp_available(void);
gboolean gst_nv_convert_frame_vpp(const GstVideoFrame *in, GstVideoFrame *out,
                                  const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                  gint interpolation, gint flip, gboolean allow_odd);
gboolean gst_nv_convert_va_buffer_vpp(GstBuffer *inbuf, const GstVideoInfo *in_info,
                                      GstBuffer *outbuf, const GstVideoInfo *out_info,
                                      const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                      gint interpolation, gint flip, gboolean allow_odd);
typedef struct GstNvConvertVaCache GstNvConvertVaCache;
GstNvConvertVaCache *gst_nv_convert_va_cache_new(void);
void gst_nv_convert_va_cache_free(GstNvConvertVaCache *cache);
NvBufSurface *gst_nv_convert_import_va_buffer(GstNvConvertVaCache *cache, GstBuffer *inbuf,
                                              const GstVideoInfo *in_info, guint gpu_id);

/* HIP path (optional). FALSE → VPP then host.
 * RGBA↔RGBA, RGBA→NV12, NV12→RGBA/RGB, NV12↔NV12, I420→RGBA, RGBA→I420,
 * I420↔NV12, I420→I420, UYVY↔NV12, UYVY↔RGBA, BGRx/RGB/BGR/GRAY8 packed
 * (host convert.c layouts); flip-method 0–7.
 * Device scratch is size-keyed / grow-only: consecutive same-size frames
 * must not hipMalloc every call.
 *
 * Device-resident: when in/out NvBufSurface already has a VA/HIP device
 * pointer (CUDA_DEVICE / nv_va_surface_hip_acquire), kernels run in-place
 * or D2D — no per-frame H2D/D2H. Host-mapped GstVideoFrame without a
 * device surface still uploads/downloads (fallback must match host convert).
 * GstBuffers carry the surface via qdata key "nvbufsurface" (existing mux
 * wrap); do not gst_buffer_map host pixel memory just to upload. */
typedef struct GstNvHipScratch GstNvHipScratch;
GstNvHipScratch *gst_nv_hip_scratch_new(void);
void gst_nv_hip_scratch_free(GstNvHipScratch *scratch);
/* hipMalloc calls that actually allocated (reuse does not increment). */
guint64 gst_nv_hip_malloc_count(void);
/* hipMemcpy HostToDevice / DeviceToHost counts (D2D does not increment). */
guint64 gst_nv_hip_h2d_count(void);
guint64 gst_nv_hip_d2h_count(void);
gboolean gst_nv_hip_available(void);
gboolean gst_nv_convert_frame_hip(const GstVideoFrame *in, GstVideoFrame *out,
                                  const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                  gint interpolation, gint flip, gboolean allow_odd);
gboolean gst_nv_convert_frame_hip_scratch(GstNvHipScratch *scratch, const GstVideoFrame *in,
                                          GstVideoFrame *out, const GstNvCrop *src_crop,
                                          const GstNvCrop *dst_crop, gint interpolation, gint flip,
                                          gboolean allow_odd);

/* Device-backed NvBufSurface convert (index into batch). FALSE if no HIP
 * device pointer on the surface. */
gboolean gst_nv_convert_surface_hip(NvBufSurface *in, guint in_idx, NvBufSurface *out,
                                    guint out_idx, const GstNvCrop *src_crop,
                                    const GstNvCrop *dst_crop, gint interpolation, gint flip,
                                    gboolean allow_odd);
gboolean gst_nv_convert_surface_hip_scratch(GstNvHipScratch *scratch, NvBufSurface *in,
                                            guint in_idx, NvBufSurface *out, guint out_idx,
                                            const GstNvCrop *src_crop, const GstNvCrop *dst_crop,
                                            gint interpolation, gint flip, gboolean allow_odd);

/* Carry NvBufSurface on a GstBuffer (qdata "nvbufsurface"). Attach takes
 * ownership of surf (Destroy on buffer free). Peek does not ref. */
NvBufSurface *gst_nv_convert_peek_surface(GstBuffer *buf);
void gst_nv_convert_attach_surface(GstBuffer *buf, NvBufSurface *surf);
void gst_nv_convert_attach_surface_memory(GstMemory *memory, NvBufSurface *surf);

#ifdef __cplusplus
}
#endif

#endif
