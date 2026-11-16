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
 * rois are copied; frame_meta pointers stay live. The device allocation is
 * hipFree'd when the batch meta is released. */
gboolean nvdspreprocess_publish_device_tensor(NvDsBatchMeta *batch, void *device_ptr,
                                              uint64_t bytes, const int *shape, int rank,
                                              const NvDsPreprocessCfg *cfg, guint gpu_id,
                                              const NvDsRoiMeta *rois, int n_rois, guint *meta_id);
/* Bound the 64-byte aligned RGBA surfaces before entering signed-index ROI gather. */
gboolean nvdspreprocess_roi_gather_safe_extents(guint src_w, guint src_h, guint dst_w, guint dst_h);

#ifdef __cplusplus
}
#endif
#endif
