/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef MAINSTREAM_AUDIO_CLASSIFIER_META_H
#define MAINSTREAM_AUDIO_CLASSIFIER_META_H
#include "nvds_audio_meta.h"
void audio_classifier_attach(NvDsBatchMeta *batch, NvDsAudioFrameMeta *frame, guint unique_id,
                             gfloat threshold, gchar *const *labels, guint n_labels,
                             const gfloat *scores, gsize n);
#endif
