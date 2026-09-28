/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVDSPREPROCESS_TENSOR_H
#define NVDSPREPROCESS_TENSOR_H

#include <gst/gst.h>
#include <gst/video/video.h>

#include "nvdsmeta.h"
#include "preprocess_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

gboolean nvdspreprocess_attach_tensor(GstBuffer *buf, NvDsBatchMeta *batch, GstVideoFrame *vf,
                                      const NvDsPreprocessCfg *cfg, guint gpu_id, guint *meta_id);
/* Bound the 64-byte aligned RGBA surfaces before entering signed-index ROI gather. */
gboolean nvdspreprocess_roi_gather_safe_extents(guint src_w, guint src_h, guint dst_w, guint dst_h);

#ifdef __cplusplus
}
#endif
#endif
