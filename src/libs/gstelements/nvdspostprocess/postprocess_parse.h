/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVDSPOSTPROCESS_PARSE_H
#define NVDSPOSTPROCESS_PARSE_H

#include <gst/gst.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#ifdef __clang__
#pragma GCC diagnostic ignored "-Wnon-c-typedef-for-linkage"
#endif
#include "gstnvdsinfer.h"
#pragma GCC diagnostic pop
#include "nvdsmeta.h"
#include "nvds_roi_meta.h"
#include "postprocess_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Parse portable detector, classifier and segmentation output metadata.
 * Device-only FP32 tensors are copied through HIP when available. */
int nvdspostprocess_parse_tensor(NvDsBatchMeta *batch, NvDsFrameMeta *frame,
                                 NvDsInferTensorMeta *tensor, const NvDsPostprocessCfg *cfg);
int nvdspostprocess_parse_tensor_for_object(NvDsBatchMeta *batch, NvDsFrameMeta *frame,
                                            NvDsObjectMeta *target, NvDsInferTensorMeta *tensor,
                                            const NvDsPostprocessCfg *cfg);
int nvdspostprocess_parse_tensor_for_roi(NvDsBatchMeta *batch, NvDsFrameMeta *frame,
                                         NvDsObjectMeta *target, NvDsRoiMeta *roi,
                                         NvDsInferTensorMeta *tensor,
                                         const NvDsPostprocessCfg *cfg);

#ifdef __cplusplus
}
#endif
#endif
