/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVDSPREPROCESS_TENSOR_H
#define NVDSPREPROCESS_TENSOR_H

#include <stdint.h>
#include <gst/gst.h>
#include <gst/video/video.h>

#include "nvdsmeta.h"
#include "nvds_roi_meta.h"
#include "preprocess_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

gboolean nvdspreprocess_attach_tensor(GstBuffer *buf, NvDsBatchMeta *batch, GstVideoFrame *vf,
                                      const NvDsPreprocessCfg *cfg, guint gpu_id, guint *meta_id);
/* Publish a device FP32 tensor the sequence custom library already filled.
 * tensor_name NULL means cfg's tensor-name (default input_rgb). rois are
 * copied; frame_meta pointers stay live. Takes device_ptr: it is hipFree'd
 * when the batch meta is released, or at once when publishing fails. */
gboolean nvdspreprocess_publish_device_tensor(NvDsBatchMeta *batch, void *device_ptr,
                                              uint64_t bytes, const int *shape, int rank,
                                              const NvDsPreprocessCfg *cfg, const char *tensor_name,
                                              guint gpu_id, const NvDsRoiMeta *rois, int n_rois,
                                              guint *meta_id);
/* Publish preprocess batch meta that carries rois but no tensor (tensor_meta
 * NULL), as DS does for a batch the custom library did not turn into one. */
gboolean nvdspreprocess_publish_rois(NvDsBatchMeta *batch, const NvDsPreprocessCfg *cfg,
                                     const NvDsRoiMeta *rois, int n_rois);
/* Bound the 64-byte aligned RGBA surfaces before entering signed-index ROI gather. */
gboolean nvdspreprocess_roi_gather_safe_extents(guint src_w, guint src_h, guint dst_w, guint dst_h);

#ifdef __cplusplus
}
#endif
#endif
