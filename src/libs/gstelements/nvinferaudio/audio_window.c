/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "audio_window.h"
#include <string.h>
struct AudioWindow {
    GByteArray *bytes;
    guint bpf, rate, channels;
    NvBufAudioFormat format;
    NvBufAudioParams params;
};
AudioWindow *audio_window_new(void)
{
    AudioWindow *w = g_new0(AudioWindow, 1);
    w->bytes = g_byte_array_new();
    return w;
}
void audio_window_free(AudioWindow *w)
{
    if (!w)
        return;
    g_byte_array_unref(w->bytes);
    g_free(w);
}
gboolean audio_window_push(AudioWindow *w, const NvBufAudioParams *in, guint frame_size,
                           guint hop_size, NvBufAudioParams *out)
{
    if (!w || !in || !out || !in->dataPtr || !in->bpf || !in->dataSize || in->dataSize % in->bpf)
        return FALSE;
    if (w->bpf && (w->bpf != in->bpf || w->rate != in->rate || w->channels != in->channels ||
                   w->format != in->format))
        g_byte_array_set_size(w->bytes, 0);
    w->bpf = in->bpf;
    w->rate = in->rate;
    w->channels = in->channels;
    w->format = in->format;
    w->params = *in;
    if (!frame_size)
        frame_size = in->dataSize / in->bpf;
    if (!hop_size)
        hop_size = frame_size;
    if ((gsize)frame_size * in->bpf > G_MAXUINT || (gsize)hop_size * in->bpf > G_MAXUINT)
        return FALSE;
    if (w->bytes->len > G_MAXUINT - in->dataSize)
        return FALSE;
    g_byte_array_append(w->bytes, in->dataPtr, in->dataSize);
    return audio_window_view(w, frame_size, out);
}
gboolean audio_window_view(AudioWindow *w, guint frame_size, NvBufAudioParams *out)
{
    if (!w || !out || !w->bpf || !w->bytes->len)
        return FALSE;
    if (!frame_size)
        frame_size = w->bytes->len / w->bpf;
    if ((gsize)frame_size * w->bpf > G_MAXUINT)
        return FALSE;
    guint needed = frame_size * w->bpf;
    if (!needed || w->bytes->len < needed)
        return FALSE;
    *out = w->params;
    out->dataPtr = w->bytes->data;
    out->dataSize = needed;
    return TRUE;
}
/* Consume after inference, when the borrowed data pointer is no longer used. */
void audio_window_advance(AudioWindow *w, guint hop_size)
{
    if (!w || !w->bpf)
        return;
    gsize bytes = (gsize)hop_size * w->bpf;
    if (bytes >= w->bytes->len)
        g_byte_array_set_size(w->bytes, 0);
    else
        g_byte_array_remove_range(w->bytes, 0, bytes);
}
