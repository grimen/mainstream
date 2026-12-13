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
/* TRUE: buffer may continue; each batch handed to the library carries a
 * preprocess batch meta, with a tensor when the library prepared one.
 * FALSE: a frame could not be read or staged, or metadata not attached. */
gboolean nvdspreprocess_sequence_push(void *session, GstBuffer *buf, NvDsBatchMeta *batch,
                                      GstVideoFrame *vf, const NvDsPreprocessCfg *cfg, guint gpu_id,
                                      guint *meta_id);

#endif
