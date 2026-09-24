/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef MAINSTREAM_AUDIO_MEL_H
#define MAINSTREAM_AUDIO_MEL_H
#include <gst/gst.h>
#include "nvbufaudio.h"
typedef struct {
    guint fft_length, hop_size, num_mels, sample_rate;
    guint window; /* 0 none, 1 hann, 2 hamming */
    gfloat p2db_ref, p2db_min_power, p2db_top_db;
} AudioMelConfig;
void audio_mel_config_init(AudioMelConfig *cfg);
gboolean audio_mel_config_parse(AudioMelConfig *cfg, const GstStructure *s);
/* Returns a CHW tensor [1, num_mels, frames] owned by caller. */
gfloat *audio_mel_transform(const NvBufAudioParams *audio, const AudioMelConfig *cfg,
                            guint *frames_out);
#endif
