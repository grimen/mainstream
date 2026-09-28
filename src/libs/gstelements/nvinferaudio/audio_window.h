/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef MAINSTREAM_AUDIO_WINDOW_H
#define MAINSTREAM_AUDIO_WINDOW_H
#include "nvbufaudio.h"
#include <glib.h>
typedef struct AudioWindow AudioWindow;
AudioWindow *audio_window_new(void);
void audio_window_free(AudioWindow *window);
/* Returns a borrowed window of frame_size samples when enough source audio is
 * accumulated. Caller must use it before the next call on this window. */
void audio_window_advance(AudioWindow *window, guint hop_size);
gboolean audio_window_push(AudioWindow *window, const NvBufAudioParams *in, guint frame_size,
                           guint hop_size, NvBufAudioParams *out);
/* Inspect the next complete window without appending another mux chunk. */
gboolean audio_window_view(AudioWindow *window, guint frame_size, NvBufAudioParams *out);
#endif
