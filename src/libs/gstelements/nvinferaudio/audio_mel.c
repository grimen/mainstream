/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "audio_mel.h"
#include <math.h>
#include <string.h>

typedef struct {
    double r, i;
} Complex;
static guint factor(guint n)
{
    for (guint p = 2; p * p <= n; ++p)
        if (n % p == 0)
            return p;
    return n;
}
/* Mixed-radix FFT; unlike zero padding this keeps the requested frequency bins. */
static void fft(const Complex *in, Complex *out, guint n, guint stride)
{
    if (n == 1) {
        *out = *in;
        return;
    }
    guint p = factor(n), m = n / p;
    Complex *parts = g_new(Complex, n);
    for (guint j = 0; j < p; ++j)
        fft(in + j * stride, parts + j * m, m, stride * p);
    for (guint k = 0; k < n; ++k) {
        double r = 0, im = 0;
        for (guint j = 0; j < p; ++j) {
            double a = -2.0 * G_PI * (double)j * (double)k / (double)n;
            Complex v = parts[j * m + k % m];
            r += v.r * cos(a) - v.i * sin(a);
            im += v.r * sin(a) + v.i * cos(a);
        }
        out[k] = (Complex){r, im};
    }
    g_free(parts);
}
void audio_mel_config_init(AudioMelConfig *c)
{
    *c = (AudioMelConfig){.fft_length = 2560,
                          .hop_size = 692,
                          .num_mels = 128,
                          .sample_rate = 44100,
                          .window = 1,
                          .p2db_ref = 1.f,
                          .p2db_min_power = 1e-10f,
                          .p2db_top_db = 80.f};
}
static gboolean get_uint(const GstStructure *s, const char *key, guint *out)
{
    const GValue *v = gst_structure_get_value(s, key);
    if (!v)
        return TRUE;
    if (G_VALUE_HOLDS_INT(v)) {
        gint i = g_value_get_int(v);
        if (i <= 0)
            return FALSE;
        *out = (guint)i;
        return TRUE;
    }
    if (G_VALUE_HOLDS_UINT(v)) {
        *out = g_value_get_uint(v);
        return *out > 0;
    }
    if (G_VALUE_HOLDS_STRING(v)) {
        const char *raw = g_value_get_string(v);
        char *end = NULL;
        guint64 n = g_ascii_strtoull(raw, &end, 10);
        if (end == raw || *end || n == 0 || n > G_MAXUINT)
            return FALSE;
        *out = (guint)n;
        return TRUE;
    }
    return FALSE;
}
static gboolean get_float(const GstStructure *s, const char *key, gfloat *out)
{
    const GValue *v = gst_structure_get_value(s, key);
    if (!v)
        return TRUE;
    gdouble d;
    if (G_VALUE_HOLDS_DOUBLE(v))
        d = g_value_get_double(v);
    else if (G_VALUE_HOLDS_FLOAT(v))
        d = g_value_get_float(v);
    else if (G_VALUE_HOLDS_INT(v))
        d = g_value_get_int(v);
    else if (G_VALUE_HOLDS_STRING(v)) {
        const char *raw = g_value_get_string(v);
        char *end = NULL;
        d = g_ascii_strtod(raw, &end);
        if (end == raw || *end)
            return FALSE;
    }
    else
        return FALSE;
    if (!isfinite(d))
        return FALSE;
    *out = (gfloat)d;
    return TRUE;
}
gboolean audio_mel_config_parse(AudioMelConfig *c, const GstStructure *s)
{
    if (!c || !s || strcmp(gst_structure_get_name(s), "melsdb"))
        return FALSE;
    AudioMelConfig t = *c;
    if (!get_uint(s, "fft_length", &t.fft_length) || !get_uint(s, "hop_size", &t.hop_size) ||
        !get_uint(s, "num_mels", &t.num_mels) || !get_uint(s, "sample_rate", &t.sample_rate) ||
        !get_float(s, "p2db_ref", &t.p2db_ref) ||
        !get_float(s, "p2db_min_power", &t.p2db_min_power) ||
        !get_float(s, "p2db_top_db", &t.p2db_top_db))
        return FALSE;
    const char *w = gst_structure_get_string(s, "dsp_window");
    if (w) {
        if (!strcmp(w, "none"))
            t.window = 0;
        else if (!strcmp(w, "hann"))
            t.window = 1;
        else if (!strcmp(w, "hamming"))
            t.window = 2;
        else
            return FALSE;
    }
    if (t.fft_length > 8192 || t.num_mels > 512 || t.p2db_ref <= 0 || t.p2db_min_power < 0 ||
        t.p2db_top_db <= 0)
        return FALSE;
    *c = t;
    return TRUE;
}
static double hz_mel(double hz)
{
    return 2595.0 * log10(1.0 + hz / 700.0);
}
static double mel_hz(double mel)
{
    return 700.0 * (pow(10.0, mel / 2595.0) - 1.0);
}
static gboolean read_sample(const NvBufAudioParams *a, gsize pos, double *v)
{
    gsize bytes = a->format == NVBUF_AUDIO_S16LE ? 2u : 4u;
    if (a->dataSize < bytes || pos > ((gsize)a->dataSize - bytes) / bytes)
        return FALSE;
    if (a->format == NVBUF_AUDIO_S16LE) {
        const guint8 *p = (const guint8 *)a->dataPtr + pos * bytes;
        *v = (gint16)((guint16)p[0] | ((guint16)p[1] << 8)) / 32768.0;
        return TRUE;
    }
    if (a->format == NVBUF_AUDIO_F32LE) {
        guint32 bits;
        memcpy(&bits, (const guint8 *)a->dataPtr + pos * bytes, 4);
        gfloat f;
        memcpy(&f, &bits, 4);
        *v = f;
        return isfinite(f);
    }
    return FALSE;
}
gfloat *audio_mel_transform(const NvBufAudioParams *a, const AudioMelConfig *c, guint *frames_out)
{
    if (frames_out)
        *frames_out = 0;
    if (!a || !c || !frames_out || !a->dataPtr || !a->channels || !a->bpf ||
        a->rate != c->sample_rate || c->fft_length < 2 || !c->hop_size || !c->num_mels ||
        (a->format != NVBUF_AUDIO_S16LE && a->format != NVBUF_AUDIO_F32LE) ||
        a->channels > a->bpf / (a->format == NVBUF_AUDIO_S16LE ? 2u : 4u) || a->dataSize % a->bpf ||
        (a->layout != NVBUF_AUDIO_INTERLEAVED && a->layout != NVBUF_AUDIO_NON_INTERLEAVED))
        return NULL;
    guint samples = a->dataSize / a->bpf;
    if (samples < c->fft_length)
        return NULL;
    /* Keep the final partial hop: the sample's 441000-sample window with
     * fft_length=2560 and hop_size=692 produces 635 time frames. */
    guint frames = (guint)(1 + ((guint64)samples - c->fft_length + c->hop_size - 1) / c->hop_size);
    guint bins = c->fft_length / 2 + 1;
    if ((gsize)frames * c->num_mels > G_MAXSIZE / sizeof(gfloat))
        return NULL;
    gfloat *result = g_new0(gfloat, (gsize)frames * c->num_mels);
    Complex *input = g_new0(Complex, c->fft_length), *spectrum = g_new(Complex, c->fft_length);
    double *power = g_new(double, bins);
    double mel_max = hz_mel(c->sample_rate / 2.0), peak = -G_MAXDOUBLE;
    for (guint f = 0; f < frames; ++f) {
        for (guint n = 0; n < c->fft_length; ++n) {
            double v = 0;
            for (guint ch = 0; ch < a->channels; ++ch) {
                gsize sample_index = (gsize)f * c->hop_size + n;
                gsize pos = a->layout == NVBUF_AUDIO_INTERLEAVED
                                ? sample_index * a->channels + ch
                                : (gsize)ch * samples + sample_index;
                double sample = 0;
                if (sample_index < samples && !read_sample(a, pos, &sample))
                    goto fail;
                v += sample;
            }
            v /= a->channels;
            if (c->window) {
                double a0 = c->window == 1 ? 0.5 : 0.54;
                v *= a0 - (1 - a0) * cos(2 * G_PI * n / (c->fft_length - 1));
            }
            input[n] = (Complex){v, 0};
        }
        fft(input, spectrum, c->fft_length, 1);
        for (guint k = 0; k < bins; ++k)
            power[k] = spectrum[k].r * spectrum[k].r + spectrum[k].i * spectrum[k].i;
        for (guint m = 0; m < c->num_mels; ++m) {
            double lo = mel_hz(mel_max * m / (c->num_mels + 1)),
                   mid = mel_hz(mel_max * (m + 1) / (c->num_mels + 1));
            double hi = mel_hz(mel_max * (m + 2) / (c->num_mels + 1)), sum = 0;
            for (guint k = 0; k < bins; ++k) {
                double hz = (double)k * c->sample_rate / c->fft_length;
                double w = hz < mid ? (hz - lo) / (mid - lo) : (hi - hz) / (hi - mid);
                if (w > 0)
                    sum += power[k] * w;
            }
            double db = 10 * log10(MAX(sum, (double)MAX(c->p2db_min_power, 1e-20f)) / c->p2db_ref);
            result[(gsize)f * c->num_mels + m] = (gfloat)db;
            if (db > peak)
                peak = db;
        }
    }
    for (gsize i = 0; i < (gsize)c->num_mels * frames; ++i)
        result[i] = MAX(result[i], (gfloat)(peak - c->p2db_top_db));
    g_free(input);
    g_free(spectrum);
    g_free(power);
    *frames_out = frames;
    return result;
fail:
    g_free(input);
    g_free(spectrum);
    g_free(power);
    g_free(result);
    return NULL;
}
