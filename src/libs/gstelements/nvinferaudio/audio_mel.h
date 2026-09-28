/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef MAINSTREAM_AUDIO_MEL_H
#define MAINSTREAM_AUDIO_MEL_H
#include <gst/gst.h>
#include "nvbufaudio.h"
typedef struct {
    guint fft_length, hop_size, num_mels, sample_rate, frames_limit;
    guint window;      /* 0 none, 1 hann, 2 hamming */
    gboolean librosa;  /* centered STFT, periodic Hann, Slaney mel + area norm */
    gfloat fmin, fmax; /* fmax=0 selects Nyquist */
    gfloat p2db_ref, p2db_min_power, p2db_top_db;
} AudioMelConfig;
void audio_mel_config_init(AudioMelConfig *cfg);
gboolean audio_mel_config_parse(AudioMelConfig *cfg, const GstStructure *s);
/* Returns a contiguous frame-major tensor [frames, num_mels] owned by caller. */
gfloat *audio_mel_transform(const NvBufAudioParams *audio, const AudioMelConfig *cfg,
                            guint *frames_out);
#endif
