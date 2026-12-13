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

/* Extent of one plane of a mapped frame, as GStreamer lays it out: the rows
 * it holds, the bytes of pixel data in one row, and the bytes a copy of the
 * whole plane spans (stride times rows). A 4:2:0 chroma plane of an odd-sized
 * frame keeps the last half-covered row and column. */
gint gst_nv_frame_plane_rows(const GstVideoFrame *frame, guint plane);
gint gst_nv_frame_plane_row_bytes(const GstVideoFrame *frame, guint plane);
gsize gst_nv_frame_plane_bytes(const GstVideoFrame *frame, guint plane);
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
/* Private: VPP the decoder's NV12 VA surface straight into slot out_idx of a
 * DMABUF-backed NV12 device surface of the same size (no scaling, crop or
 * flip). Returns TRUE only when the output pixels are complete. FALSE leaves
 * the output unspecified and the caller converts through another path. */
__attribute__((visibility("hidden"))) gboolean
gst_nv_convert_va_buffer_to_surface(GstNvConvertVaCache *cache, GstBuffer *inbuf,
                                    const GstVideoInfo *in_info, NvBufSurface *out, guint out_idx);
/* Private handoff: *ready is reset on every call and is true only after the
 * current VA producer and an internally owned linear copy have completed.
 * It is valid solely for the caller's current read-only borrow, while the
 * import cache remains serialized and the returned surface stays retained. */
__attribute__((visibility("hidden"))) NvBufSurface *
gst_nv_convert_import_va_buffer_ready(GstNvConvertVaCache *cache, GstBuffer *inbuf,
                                      const GstVideoInfo *in_info, guint gpu_id, gboolean *ready);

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
/* in_nvmm / out_nvmm: the frame's caps carry memory:NVMM, so its buffer memory
 * may be an NvBufSurface descriptor. Otherwise only a surface attached to the
 * buffer counts and the mapped memory is pixels. gst_nv_convert_frame_hip
 * treats both frames as raw. */
gboolean gst_nv_convert_frame_hip_scratch(GstNvHipScratch *scratch, const GstVideoFrame *in,
                                          GstVideoFrame *out, const GstNvCrop *src_crop,
                                          const GstNvCrop *dst_crop, gint interpolation, gint flip,
                                          gboolean allow_odd, gboolean in_nvmm, gboolean out_nvmm);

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
/* Only the immediately completed, read-only private VA import above may use
 * this path. Arbitrary device/DMABUF surfaces must use the generic entry. */
__attribute__((visibility("hidden"))) gboolean gst_nv_convert_va_ready_hip_scratch(
    GstNvHipScratch *scratch, NvBufSurface *in, guint in_idx, NvBufSurface *out, guint out_idx,
    const GstNvCrop *src_crop, const GstNvCrop *dst_crop, gint interpolation, gint flip,
    gboolean allow_odd);

/* Carry NvBufSurface on a GstBuffer (qdata "nvbufsurface"). Attach takes
 * ownership of surf (Destroy on buffer free). Peek does not ref. */
NvBufSurface *gst_nv_convert_peek_surface(GstBuffer *buf);
void gst_nv_convert_attach_surface(GstBuffer *buf, NvBufSurface *surf);
void gst_nv_convert_attach_surface_memory(GstMemory *memory, NvBufSurface *surf);

#ifdef __cplusplus
}
#endif

#endif
