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
#include "postprocess_cfg.h"

#ifdef __cplusplus
extern "C" {
#endif

/* CPU detector parse of NvDsInferTensorMeta. Dummy v1 layout: 6-float
 * detections [left, top, width, height, confidence, class_id] (NCHW/flat).
 * Returns number of objects attached. */
int nvdspostprocess_parse_tensor(NvDsBatchMeta *batch, NvDsFrameMeta *frame,
                                 NvDsInferTensorMeta *tensor, const NvDsPostprocessCfg *cfg);

#ifdef __cplusplus
}
#endif
#endif
