/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVDSPREPROCESS_SEQUENCE_H
#define NVDSPREPROCESS_SEQUENCE_H

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsmeta.h"
#include "preprocess_cfg.h"

void *nvdspreprocess_sequence_open(NvDsPreprocessCfg *cfg, const char *config_path, guint gpu_id);
void nvdspreprocess_sequence_close(void *session);
/* TRUE: buffer may continue (tensor attached, or the 32-frame window is not ready).
 * FALSE: the custom library or the scaled ROI handoff failed. */
gboolean nvdspreprocess_sequence_push(void *session, GstBuffer *buf, NvDsBatchMeta *batch,
                                      GstVideoFrame *vf, const NvDsPreprocessCfg *cfg, guint gpu_id,
                                      guint *meta_id);

#endif
