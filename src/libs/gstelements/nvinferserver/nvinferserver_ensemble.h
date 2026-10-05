/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFERSERVER_ENSEMBLE_H
#define NVINFERSERVER_ENSEMBLE_H

#include "nvinferserver_cfg.h"

#include <gst/gst.h>
#include "nvdsmeta.h"

G_BEGIN_DECLS

/* Primary_Detector and triton_custom_backend_ensemble. Other models stay on
 * the existing single-output engine. */
gboolean nvinferserver_ensemble_handles(const NvInferServerCfg *cfg);

/* mainstream change (#459): schedule the unmodified ensemble. Detector boxes
 * come from output_cov/Sigmoid:0 and output_bbox/BiasAdd:0. Secondary runs
 * the custom processor, the recommended.cc count backend, then both
 * classifiers. Returns FALSE when that path fails. */
gboolean nvinferserver_ensemble_transform(const NvInferServerCfg *cfg, const gchar *config_path,
                                          GstBuffer *buf, NvDsBatchMeta *batch, gint frame_w,
                                          gint frame_h);

G_END_DECLS
#endif
