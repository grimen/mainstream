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

#ifdef __cplusplus
}
#endif
#endif
