/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Feature, window and classifier-meta contracts of nvinferaudio on the host.
 *
 * Expected values come from published definitions, not from audio_mel.c:
 *  - HTK mel scale: mel = 2595 log10(1 + f / 700) (O'Shaughnessy; librosa
 *    hz_to_mel(htk=True)). Slaney scale: linear 3 mel per 200 Hz below
 *    1 kHz, logarithmic above with step log(6.4) / 27 (librosa hz_to_mel).
 *    A mel filter m is the triangle over the (m, m+1, m+2) points of
 *    n_mels + 2 equally spaced mel values between fmin and fmax.
 *  - librosa power_to_db: 10 log10(max(S, amin) / ref), then floored at
 *    max - top_db. librosa center=True STFT has 1 + len // hop frames.
 *  - librosa to_mono averages the channels; librosa rejects non-finite audio.
 *  - Int16 PCM normalized by 1 / 32768 (librosa / soundfile convention).
 *  - Gst-nvinferaudio audio-framesize / audio-hopsize: one inference window of
 *    framesize samples per source every hopsize samples.
 *  - Classifier threshold (src/utils/nvdsinfer
 *    nvdsinfer_context_impl_output_parsing.cpp parseAttributesFromSoftmaxLayers):
 *    a label is attached only when its probability is strictly greater than
 *    the threshold.
 */
#include "audio_mel.h"
#include "audio_window.h"
#include "audio_classifier_meta.h"
#include <math.h>
#include <string.h>
#include <sys/mman.h>

static double htk_mel(double hz)
{
    return 2595.0 * log10(1.0 + hz / 700.0);
}
static double htk_hz(double mel)
{
    return 700.0 * (pow(10.0, mel / 2595.0) - 1.0);
}
static double slaney_mel(double hz)
{
    return hz < 1000.0 ? 3.0 * hz / 200.0 : 15.0 + log(hz / 1000.0) * 27.0 / log(6.4);
}
static double slaney_hz(double mel)
{
    return mel < 15.0 ? 200.0 * mel / 3.0 : 1000.0 * exp((mel - 15.0) * log(6.4) / 27.0);
}

/* Index of the triangular filter with the largest response at hz. */
static guint filter_for(double hz, guint n_mels, double fmin, double fmax, gboolean slaney)
{
    double lo = slaney ? slaney_mel(fmin) : htk_mel(fmin);
    double hi = slaney ? slaney_mel(fmax) : htk_mel(fmax);
    guint best = 0;
    double best_w = -1;
    for (guint m = 0; m < n_mels; ++m) {
        double p[3];
        for (guint j = 0; j < 3; ++j) {
            double mel = lo + (hi - lo) * (m + j) / (n_mels + 1);
            p[j] = slaney ? slaney_hz(mel) : htk_hz(mel);
        }
        double w = MAX(0.0, MIN((hz - p[0]) / (p[1] - p[0]), (p[2] - hz) / (p[2] - p[1])));
        if (slaney)
            w *= 2.0 / (p[2] - p[0]);
        if (w > best_w) {
            best_w = w;
            best = m;
        }
    }
    return best;
}

static GstStructure *melsdb(const char *fields)
{
    gchar *text = g_strdup_printf("melsdb,%s", fields);
    GstStructure *s = gst_structure_from_string(text, NULL);
    g_free(text);
    g_assert_nonnull(s);
    return s;
}

static gint16 *tone_s16(guint n, double hz, guint rate, double amp)
{
    gint16 *v = g_new(gint16, n);
    for (guint i = 0; i < n; ++i)
        v[i] = (gint16)lrint(amp * 32767.0 * sin(2 * G_PI * hz * i / rate));
    return v;
}

static NvBufAudioParams s16_params(gint16 *data, guint samples, guint channels, guint rate)
{
    return (NvBufAudioParams){.layout = NVBUF_AUDIO_INTERLEAVED,
                              .format = NVBUF_AUDIO_S16LE,
                              .channels = channels,
                              .rate = rate,
                              .bpf = 2 * channels,
                              .dataSize = samples * 2 * channels,
                              .dataPtr = data};
}

static guint argmax(const gfloat *v, guint n)
{
    guint best = 0;
    for (guint i = 1; i < n; ++i)
        if (v[i] > v[best])
            best = i;
    return best;
}

/* A 1 kHz tone puts its energy in the mel filter whose triangle peaks
 * nearest 1 kHz, for the HTK frontend under each window, and for the
 * Slaney (librosa) frontend. Bin 32 of a 512-point FFT at 16 kHz is 1 kHz. */
static void test_tone_lands_in_its_mel_bin(void)
{
    const guint rate = 16000, n = 4096, n_mels = 40;
    gint16 *tone = tone_s16(n, 1000.0, rate, 0.5);
    NvBufAudioParams a = s16_params(tone, n, 1, rate);
    struct {
        const char *fields;
        double fmin, fmax;
        gboolean slaney;
    } cases[] = {
        {"dsp_window=none", 0, 8000, FALSE},
        {"dsp_window=hann", 0, 8000, FALSE},
        {"dsp_window=hamming", 0, 8000, FALSE},
        {"dsp_window=hamming,fmin=(float)300.0,fmax=(float)4000.0,frontend=htk", 300, 4000, FALSE},
        {"dsp_window=hann,frontend=librosa,fmin=(double)20.0", 20, 8000, TRUE},
        {"dsp_window=hann,frontend=librosa,fmax=(int)6000", 0, 6000, TRUE},
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); ++i) {
        AudioMelConfig c;
        audio_mel_config_init(&c);
        gchar *f = g_strdup_printf("fft_length=512,hop_size=256,num_mels=40,sample_rate=16000,%s",
                                   cases[i].fields);
        GstStructure *s = melsdb(f);
        g_free(f);
        g_assert_true(audio_mel_config_parse(&c, s));
        gst_structure_free(s);
        guint frames = 0;
        gfloat *mel = audio_mel_transform(&a, &c, &frames);
        g_assert_nonnull(mel);
        guint want = filter_for(1000.0, n_mels, cases[i].fmin, cases[i].fmax, cases[i].slaney);
        /* Interior frames only: centered frames at the edges see padding. */
        for (guint fr = 2; fr + 2 < frames; ++fr)
            g_assert_cmpuint(argmax(mel + fr * n_mels, n_mels), ==, want);
        g_free(mel);
    }
    g_free(tone);
}

/* librosa center=True frame count and power_to_db of silence: with amin
 * 1e-10 and ref 1, an all-zero signal is -100 dB in every bin. */
static void test_silence_and_frame_count(void)
{
    AudioMelConfig c;
    audio_mel_config_init(&c);
    GstStructure *s = melsdb("fft_length=64,hop_size=16,num_mels=8,sample_rate=8000,"
                             "frontend=librosa,p2db_min_power=(float)1e-10");
    g_assert_true(audio_mel_config_parse(&c, s));
    gst_structure_free(s);
    gint16 zeros[200] = {0};
    NvBufAudioParams a = s16_params(zeros, 200, 1, 8000);
    guint frames = 0;
    gfloat *mel = audio_mel_transform(&a, &c, &frames);
    g_assert_nonnull(mel);
    g_assert_cmpuint(frames, ==, 1 + 200 / 16);
    for (guint i = 0; i < frames * 8; ++i)
        g_assert_cmpfloat_with_epsilon(mel[i], -100.0f, 1e-3f);
    g_free(mel);
    /* frames_limit truncates the time axis. */
    c.frames_limit = 4;
    mel = audio_mel_transform(&a, &c, &frames);
    g_assert_nonnull(mel);
    g_assert_cmpuint(frames, ==, 4);
    g_free(mel);
}

/* power_to_db(S, ref): doubling ref lowers every unclamped value by
 * 10 log10 2 dB; top_db floors everything at max - top_db. */
static void test_power_to_db_ref_and_top_db(void)
{
    const guint rate = 16000, n = 2048;
    gint16 *tone = tone_s16(n, 1000.0, rate, 0.5);
    NvBufAudioParams a = s16_params(tone, n, 1, rate);
    AudioMelConfig c;
    audio_mel_config_init(&c);
    c.fft_length = 512;
    c.hop_size = 256;
    c.num_mels = 40;
    c.sample_rate = rate;
    c.p2db_top_db = 1000.f;
    guint frames = 0, frames2 = 0;
    gfloat *ref1 = audio_mel_transform(&a, &c, &frames);
    c.p2db_ref = 2.f;
    gfloat *ref2 = audio_mel_transform(&a, &c, &frames2);
    g_assert_nonnull(ref1);
    g_assert_nonnull(ref2);
    g_assert_cmpuint(frames, ==, frames2);
    for (guint i = 0; i < frames * 40; ++i)
        g_assert_cmpfloat_with_epsilon(ref1[i] - ref2[i], 10.0 * log10(2.0), 1e-3);
    c.p2db_ref = 1.f;
    c.p2db_top_db = 20.f;
    gfloat *top = audio_mel_transform(&a, &c, &frames2);
    g_assert_nonnull(top);
    gfloat peak = ref1[argmax(ref1, frames * 40)];
    for (guint i = 0; i < frames * 40; ++i) {
        g_assert_cmpfloat(top[i], >=, peak - 20.f - 1e-3f);
        g_assert_cmpfloat_with_epsilon(top[i], MAX(ref1[i], peak - 20.f), 1e-3f);
    }
    g_free(top);
    g_free(ref1);
    g_free(ref2);
    g_free(tone);
}

/* S16 x / 32768 and F32 x describe the same audio; channels are averaged in
 * either layout, so a stereo pair (x, -x) is silence and (x, x) equals mono. */
static void test_formats_and_channels(void)
{
    const guint rate = 8000, n = 512;
    AudioMelConfig c;
    audio_mel_config_init(&c);
    c.fft_length = 128;
    c.hop_size = 64;
    c.num_mels = 10;
    c.sample_rate = rate;
    c.librosa = TRUE;
    gint16 *mono = tone_s16(n, 1000.0, rate, 0.25);
    gfloat *f32 = g_new(gfloat, n);
    gint16 *same = g_new(gint16, 2 * n), *anti = g_new(gint16, 2 * n);
    gint16 *planar_anti = g_new(gint16, 2 * n);
    for (guint i = 0; i < n; ++i) {
        f32[i] = mono[i] / 32768.0f;
        same[2 * i] = same[2 * i + 1] = mono[i];
        anti[2 * i] = mono[i];
        anti[2 * i + 1] = (gint16)-mono[i];
        planar_anti[i] = mono[i];
        planar_anti[n + i] = (gint16)-mono[i];
    }
    guint frames = 0, fr = 0;
    NvBufAudioParams a = s16_params(mono, n, 1, rate);
    gfloat *ref = audio_mel_transform(&a, &c, &frames);
    g_assert_nonnull(ref);
    g_assert_cmpuint(frames, ==, 1 + n / 64);

    NvBufAudioParams b = {.layout = NVBUF_AUDIO_INTERLEAVED,
                          .format = NVBUF_AUDIO_F32LE,
                          .channels = 1,
                          .rate = rate,
                          .bpf = 4,
                          .dataSize = n * 4,
                          .dataPtr = f32};
    gfloat *mel = audio_mel_transform(&b, &c, &fr);
    g_assert_nonnull(mel);
    g_assert_cmpuint(fr, ==, frames);
    for (guint i = 0; i < frames * 10; ++i)
        g_assert_cmpfloat_with_epsilon(mel[i], ref[i], 1e-2f);
    g_free(mel);

    b = s16_params(same, n, 2, rate);
    mel = audio_mel_transform(&b, &c, &fr);
    g_assert_nonnull(mel);
    for (guint i = 0; i < frames * 10; ++i)
        g_assert_cmpfloat_with_epsilon(mel[i], ref[i], 1e-3f);
    g_free(mel);

    gint16 zeros[512] = {0};
    b = s16_params(zeros, n, 1, rate);
    gfloat *silent = audio_mel_transform(&b, &c, &fr);
    g_assert_nonnull(silent);
    b = s16_params(anti, n, 2, rate);
    mel = audio_mel_transform(&b, &c, &fr);
    g_assert_nonnull(mel);
    for (guint i = 0; i < frames * 10; ++i)
        g_assert_cmpfloat_with_epsilon(mel[i], silent[i], 1e-3f);
    g_free(mel);
    b = s16_params(planar_anti, n, 2, rate);
    b.layout = NVBUF_AUDIO_NON_INTERLEAVED;
    mel = audio_mel_transform(&b, &c, &fr);
    g_assert_nonnull(mel);
    for (guint i = 0; i < frames * 10; ++i)
        g_assert_cmpfloat_with_epsilon(mel[i], silent[i], 1e-3f);
    g_free(mel);
    g_free(silent);

    /* Non-finite float audio is not valid input. */
    f32[100] = NAN;
    b = (NvBufAudioParams){.layout = NVBUF_AUDIO_INTERLEAVED,
                           .format = NVBUF_AUDIO_F32LE,
                           .channels = 1,
                           .rate = rate,
                           .bpf = 4,
                           .dataSize = n * 4,
                           .dataPtr = f32};
    g_assert_null(audio_mel_transform(&b, &c, &fr));
    g_assert_cmpuint(fr, ==, 0);
    g_free(ref);
    g_free(mono);
    g_free(f32);
    g_free(same);
    g_free(anti);
    g_free(planar_anti);
}

/* Inputs the transform cannot describe as audio are refused. */
static void test_transform_rejects(void)
{
    AudioMelConfig c;
    audio_mel_config_init(&c);
    c.fft_length = 8;
    c.hop_size = 4;
    c.num_mels = 3;
    c.sample_rate = 8000;
    gint16 v[16] = {0};
    NvBufAudioParams a = s16_params(v, 16, 1, 8000), b;
    guint frames = 7;
    g_assert_null(audio_mel_transform(NULL, &c, &frames));
    g_assert_cmpuint(frames, ==, 0);
    g_assert_null(audio_mel_transform(&a, NULL, &frames));
    g_assert_null(audio_mel_transform(&a, &c, NULL));
    b = a;
    b.dataPtr = NULL;
    g_assert_null(audio_mel_transform(&b, &c, &frames));
    b = a;
    b.format = NVBUF_AUDIO_U8;
    g_assert_null(audio_mel_transform(&b, &c, &frames));
    b = a;
    b.layout = (NvBufAudioLayout)7;
    g_assert_null(audio_mel_transform(&b, &c, &frames));
    b = a;
    b.dataSize = 15; /* not whole frames */
    g_assert_null(audio_mel_transform(&b, &c, &frames));
    b = a;
    b.dataSize = 6; /* fewer samples than one non-centered FFT */
    g_assert_null(audio_mel_transform(&b, &c, &frames));
    g_assert_cmpuint(frames, ==, 0);
}

/* melsdb accepts its numeric keys as int, uint or string, and its float keys
 * as double, float, int or string. Invalid values leave the config intact. */
static void test_config_parse(void)
{
    AudioMelConfig c, before;
    audio_mel_config_init(&c);
    GstStructure *s = melsdb("fft_length=(uint)1024,hop_size=(string)256,num_mels=(int)64,"
                             "sample_rate=(string)22050,frames_limit=(uint)10,"
                             "fmin=(string)25.5,fmax=(int)8000,p2db_ref=(double)2.0,"
                             "p2db_min_power=(float)1e-5,p2db_top_db=(string)60");
    g_assert_true(audio_mel_config_parse(&c, s));
    gst_structure_free(s);
    g_assert_cmpuint(c.fft_length, ==, 1024);
    g_assert_cmpuint(c.hop_size, ==, 256);
    g_assert_cmpuint(c.num_mels, ==, 64);
    g_assert_cmpuint(c.sample_rate, ==, 22050);
    g_assert_cmpuint(c.frames_limit, ==, 10);
    g_assert_cmpfloat_with_epsilon(c.fmin, 25.5f, 1e-6f);
    g_assert_cmpfloat_with_epsilon(c.fmax, 8000.f, 1e-3f);
    g_assert_cmpfloat_with_epsilon(c.p2db_ref, 2.f, 1e-6f);
    g_assert_cmpfloat_with_epsilon(c.p2db_top_db, 60.f, 1e-6f);
    g_assert_false(c.librosa);

    const char *bad[] = {
        "fft_length=(int)0",
        "fft_length=(int)-4",
        "hop_size=(uint)0",
        "num_mels=(string)abc",
        "num_mels=(string)0",
        "num_mels=(string)12x",
        "sample_rate=(string)99999999999",
        "hop_size=(boolean)true",
        "fmin=(string)low",
        "fmin=(string)inf",
        "fmax=(boolean)true",
        "fmin=(float)-1.0",
        "fmin=(float)11025.0",
        "fmax=(float)-5.0",
        "fmin=(float)500.0,fmax=(float)400.0",
        "fmax=(float)12000.0",
        "p2db_ref=(float)0.0",
        "p2db_top_db=(float)0.0",
        "p2db_min_power=(float)-1.0",
        "dsp_window=blackman",
        "frontend=torchaudio",
    };
    for (guint i = 0; i < G_N_ELEMENTS(bad); ++i) {
        before = c;
        s = melsdb(bad[i]);
        g_assert_false(audio_mel_config_parse(&c, s));
        gst_structure_free(s);
        g_assert_true(memcmp(&before, &c, sizeof c) == 0);
    }
    s = gst_structure_new_empty("spectrogram");
    g_assert_false(audio_mel_config_parse(&c, s));
    g_assert_false(audio_mel_config_parse(NULL, s));
    gst_structure_free(s);
    g_assert_false(audio_mel_config_parse(&c, NULL));
    s = melsdb("frontend=librosa");
    g_assert_true(audio_mel_config_parse(&c, s));
    gst_structure_free(s);
    g_assert_true(c.librosa);
    s = melsdb("frontend=htk");
    g_assert_true(audio_mel_config_parse(&c, s));
    gst_structure_free(s);
    g_assert_false(c.librosa);
}

/* framesize F and hopsize H over N samples give floor((N - F) / H) + 1
 * windows, window k starting at sample k * H, however the samples arrive. */
static void test_window_count_and_position(void)
{
    const guint F = 6, H = 4, N = 30;
    gint16 v[30];
    for (guint i = 0; i < N; ++i)
        v[i] = (gint16)i;
    const guint chunks[] = {1, 7, 3, 11, 8};
    AudioWindow *w = audio_window_new();
    guint got = 0, pos = 0;
    for (guint c = 0; c < G_N_ELEMENTS(chunks); ++c) {
        NvBufAudioParams in = s16_params(v + pos, chunks[c], 1, 8000), out;
        pos += chunks[c];
        gboolean ready = audio_window_push(w, &in, F, H, &out);
        while (ready) {
            g_assert_cmpuint(out.dataSize, ==, F * 2);
            g_assert_cmpint(((gint16 *)out.dataPtr)[0], ==, (gint)(got * H));
            g_assert_cmpint(((gint16 *)out.dataPtr)[F - 1], ==, (gint)(got * H + F - 1));
            got++;
            audio_window_advance(w, H);
            ready = audio_window_view(w, F, &out);
        }
    }
    g_assert_cmpuint(pos, ==, N);
    g_assert_cmpuint(got, ==, (N - F) / H + 1);
    audio_window_free(w);
}

/* Unset framesize/hopsize: each mux chunk is one window. A hop beyond the
 * window drops the skipped samples. A change of stream format restarts it. */
static void test_window_defaults_and_resets(void)
{
    AudioWindow *w = audio_window_new();
    gint16 v[8] = {1, 2, 3, 4, 5, 6, 7, 8};
    NvBufAudioParams in = s16_params(v, 3, 1, 8000), out;
    g_assert_true(audio_window_push(w, &in, 0, 0, &out));
    g_assert_cmpuint(out.dataSize, ==, 6);
    audio_window_advance(w, 3);
    g_assert_false(audio_window_view(w, 3, &out));

    in = s16_params(v, 4, 1, 8000);
    g_assert_false(audio_window_push(w, &in, 5, 10, &out));
    in = s16_params(v + 4, 4, 1, 8000);
    g_assert_true(audio_window_push(w, &in, 5, 10, &out));
    audio_window_advance(w, 10); /* hop past all buffered audio */
    g_assert_false(audio_window_view(w, 1, &out));

    /* Rate change: the three buffered 8 kHz samples are not mixed with 16 kHz. */
    in = s16_params(v, 3, 1, 8000);
    g_assert_false(audio_window_push(w, &in, 4, 4, &out));
    in = s16_params(v + 3, 3, 1, 16000);
    g_assert_false(audio_window_push(w, &in, 4, 4, &out));
    in = s16_params(v + 6, 1, 1, 16000);
    g_assert_true(audio_window_push(w, &in, 4, 4, &out));
    g_assert_cmpuint(out.rate, ==, 16000);
    g_assert_cmpint(((gint16 *)out.dataPtr)[0], ==, 4);
    /* frame_size 0 in view: everything buffered. */
    g_assert_true(audio_window_view(w, 0, &out));
    g_assert_cmpuint(out.dataSize, ==, 8);

    /* Malformed chunks are refused and do not disturb the window. */
    NvBufAudioParams bad = in;
    g_assert_false(audio_window_push(NULL, &in, 4, 4, &out));
    g_assert_false(audio_window_push(w, NULL, 4, 4, &out));
    g_assert_false(audio_window_push(w, &in, 4, 4, NULL));
    bad.dataPtr = NULL;
    g_assert_false(audio_window_push(w, &bad, 4, 4, &out));
    bad = in;
    bad.bpf = 0;
    g_assert_false(audio_window_push(w, &bad, 4, 4, &out));
    bad = in;
    bad.dataSize = 0;
    g_assert_false(audio_window_push(w, &bad, 4, 4, &out));
    bad = in;
    bad.dataSize = 3;
    g_assert_false(audio_window_push(w, &bad, 4, 4, &out));
    /* A window larger than addressable bytes cannot be formed. */
    g_assert_false(audio_window_push(w, &in, G_MAXUINT, 4, &out));
    g_assert_false(audio_window_push(w, &in, 4, G_MAXUINT, &out));
    g_assert_false(audio_window_view(w, G_MAXUINT, &out));
    /* A chunk whose size would overflow the buffered byte count is refused
     * before its data is touched (8 bytes are buffered here). */
    bad = in;
    bad.dataSize = G_MAXUINT - 1;
    g_assert_false(audio_window_push(w, &bad, 4, 4, &out));
    g_assert_true(audio_window_view(w, 4, &out));
    g_assert_cmpint(((gint16 *)out.dataPtr)[0], ==, 4);
    g_assert_false(audio_window_view(NULL, 4, &out));
    g_assert_false(audio_window_view(w, 4, NULL));
    audio_window_free(w);

    w = audio_window_new();
    g_assert_false(audio_window_view(w, 4, &out));
    audio_window_advance(w, 4); /* nothing buffered yet */
    audio_window_advance(NULL, 4);
    audio_window_free(w);
    audio_window_free(NULL);
}

static void clear_frame(NvDsBatchMeta *batch, NvDsAudioFrameMeta *frame)
{
    for (GList *l = frame->classifier_meta_list; l; l = l->next) {
        NvDsClassifierMeta *cm = l->data;
        nvds_clear_label_info_meta_list(cm, cm->label_info_list);
        cm->label_info_list = NULL;
    }
    nvds_clear_meta_list(batch, frame->classifier_meta_list, batch->classifier_meta_pool);
    frame->classifier_meta_list = NULL;
}

/* A score equal to the threshold is not above it: no label. */
static void test_threshold_is_strict(void)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsAudioFrameMeta frame = {0};
    frame.base_meta.batch_meta = batch;
    gchar *labels[] = {"silence", "siren"};
    gfloat scores[] = {0.25f, 0.5f};
    audio_classifier_attach(batch, &frame, 3, 0.5f, labels, 2, scores, 2);
    g_assert_null(frame.classifier_meta_list);
    audio_classifier_attach(batch, &frame, 3, 0.49f, labels, 2, scores, 2);
    g_assert_nonnull(frame.classifier_meta_list);
    g_assert_cmpstr(frame.class_label, ==, "siren");
    clear_frame(batch, &frame);
    nvds_destroy_batch_meta(batch);
}

/* The best finite score wins; NaN scores never do; an index past the label
 * file is reported as "unknown" with its class id and probability. */
/* includes/nvdsmeta.h does not promise the acquire calls never return NULL.
 * -Wl,--wrap lets a test make either one come back empty. */
static gboolean g_no_classifier_meta, g_no_label_meta;
NvDsClassifierMeta *__real_nvds_acquire_classifier_meta_from_pool(NvDsBatchMeta *b);
NvDsClassifierMeta *__wrap_nvds_acquire_classifier_meta_from_pool(NvDsBatchMeta *b);
NvDsClassifierMeta *__wrap_nvds_acquire_classifier_meta_from_pool(NvDsBatchMeta *b)
{
    return g_no_classifier_meta ? NULL : __real_nvds_acquire_classifier_meta_from_pool(b);
}
NvDsLabelInfo *__real_nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *b);
NvDsLabelInfo *__wrap_nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *b);
NvDsLabelInfo *__wrap_nvds_acquire_label_info_meta_from_pool(NvDsBatchMeta *b)
{
    return g_no_label_meta ? NULL : __real_nvds_acquire_label_info_meta_from_pool(b);
}

/* The pool has no meta to give: nothing is attached and the one meta that
 * was acquired goes back to its pool. */
static void test_classifier_meta_unavailable(void)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    gchar *labels[] = {"a", "b"};
    gfloat scores[] = {0.2f, 0.9f};
    gboolean *which[] = {&g_no_classifier_meta, &g_no_label_meta};
    for (guint i = 0; i < G_N_ELEMENTS(which); i++) {
        guint cls_full = batch->classifier_meta_pool->num_full_elements;
        guint lbl_full = batch->label_info_meta_pool->num_full_elements;
        NvDsAudioFrameMeta frame = {0};
        frame.base_meta.batch_meta = batch;
        frame.class_id = -1;
        *which[i] = TRUE;
        audio_classifier_attach(batch, &frame, 4, 0.5f, labels, 2, scores, 2);
        *which[i] = FALSE;
        g_assert_true(frame.bInferDone);
        g_assert_null(frame.classifier_meta_list);
        g_assert_cmpint(frame.class_id, ==, -1);
        g_assert_cmpstr(frame.class_label, ==, "");
        g_assert_cmpuint(batch->classifier_meta_pool->num_full_elements, ==, cls_full);
        g_assert_cmpuint(batch->label_info_meta_pool->num_full_elements, ==, lbl_full);
    }
    /* The pools still serve the next attach. */
    NvDsAudioFrameMeta frame = {0};
    frame.base_meta.batch_meta = batch;
    audio_classifier_attach(batch, &frame, 4, 0.5f, labels, 2, scores, 2);
    g_assert_cmpuint(g_list_length(frame.classifier_meta_list), ==, 1);
    g_assert_cmpstr(frame.class_label, ==, "b");
    clear_frame(batch, &frame);
    nvds_destroy_batch_meta(batch);
}

static void test_classifier_best_score(void)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsAudioFrameMeta frame = {0};
    frame.base_meta.batch_meta = batch;
    gchar *labels[] = {"a", "b"};
    gfloat scores[] = {NAN, 0.2f, 0.3f, NAN, 0.9f, 0.1f};
    audio_classifier_attach(batch, &frame, 4, 0.5f, labels, 2, scores, 6);
    g_assert_true(frame.bInferDone);
    g_assert_cmpint(frame.class_id, ==, 4);
    g_assert_cmpfloat(frame.confidence, ==, 0.9f);
    g_assert_cmpstr(frame.class_label, ==, "unknown");
    NvDsClassifierMeta *cm = frame.classifier_meta_list->data;
    /* nvdsmeta.h: num_labels is the number of labels the classifier produced. */
    g_assert_cmpuint(g_list_length(cm->label_info_list), ==, 1);
    g_assert_cmpuint(cm->num_labels, ==, 1);
    NvDsLabelInfo *li = cm->label_info_list->data;
    g_assert_cmpuint(li->result_class_id, ==, 4);
    g_assert_cmpuint(li->num_classes, ==, 6);
    g_assert_cmpfloat(li->result_prob, ==, 0.9f);
    g_assert_cmpstr(li->result_label, ==, "unknown");
    clear_frame(batch, &frame);

    /* No labels at all and a NaN-only output: inference ran, nothing attached. */
    memset(&frame, 0, sizeof frame);
    frame.base_meta.batch_meta = batch;
    gfloat nans[] = {NAN, NAN};
    audio_classifier_attach(batch, &frame, 4, 0.f, NULL, 0, nans, 2);
    g_assert_true(frame.bInferDone);
    g_assert_null(frame.classifier_meta_list);
    gfloat one[] = {0.7f};
    audio_classifier_attach(batch, &frame, 4, 0.f, NULL, 0, one, 1);
    g_assert_cmpstr(frame.class_label, ==, "unknown");
    clear_frame(batch, &frame);

    /* Nothing to attach to or from. */
    memset(&frame, 0, sizeof frame);
    audio_classifier_attach(NULL, &frame, 4, 0.f, labels, 2, one, 1);
    audio_classifier_attach(batch, NULL, 4, 0.f, labels, 2, one, 1);
    audio_classifier_attach(batch, &frame, 4, 0.f, labels, 2, NULL, 1);
    audio_classifier_attach(batch, &frame, 4, 0.f, labels, 2, one, 0);
    g_assert_false(frame.bInferDone);
    nvds_destroy_batch_meta(batch);
}

/* The [frames, num_mels] float tensor of a 2 GiB S16 input with hop 1 and
 * G_MAXUINT mels has more elements than a gsize byte count can hold: no
 * tensor, instead of a wrapped allocation size. */
static void test_unrepresentable_tensor(void)
{
    const gsize bytes = (gsize)1 << 31;
    void *pcm = mmap(NULL, bytes, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    g_assert_true(pcm != MAP_FAILED);
    AudioMelConfig c;
    audio_mel_config_init(&c);
    c.sample_rate = 8000;
    c.fft_length = 2;
    c.hop_size = 1;
    c.librosa = TRUE;
    c.frames_limit = 0;
    c.num_mels = G_MAXUINT;
    NvBufAudioParams a = {.layout = NVBUF_AUDIO_INTERLEAVED,
                          .format = NVBUF_AUDIO_S16LE,
                          .channels = 1,
                          .rate = 8000,
                          .bpf = 2,
                          .dataSize = (guint32)bytes,
                          .dataPtr = pcm};
    guint frames = 7;
    g_assert_null(audio_mel_transform(&a, &c, &frames));
    g_assert_cmpuint(frames, ==, 0);
    munmap(pcm, bytes);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/nvinferaudio/features/tone_mel_bin", test_tone_lands_in_its_mel_bin);
    g_test_add_func("/nvinferaudio/features/silence_frames", test_silence_and_frame_count);
    g_test_add_func("/nvinferaudio/features/power_to_db", test_power_to_db_ref_and_top_db);
    g_test_add_func("/nvinferaudio/features/formats_channels", test_formats_and_channels);
    g_test_add_func("/nvinferaudio/features/rejects", test_transform_rejects);
    g_test_add_func("/nvinferaudio/features/unrepresentable", test_unrepresentable_tensor);
    g_test_add_func("/nvinferaudio/features/config_parse", test_config_parse);
    g_test_add_func("/nvinferaudio/window/count_position", test_window_count_and_position);
    g_test_add_func("/nvinferaudio/window/defaults_resets", test_window_defaults_and_resets);
    g_test_add_func("/nvinferaudio/meta/threshold_strict", test_threshold_is_strict);
    g_test_add_func("/nvinferaudio/meta/best_score", test_classifier_best_score);
    g_test_add_func("/nvinferaudio/meta/pool_empty", test_classifier_meta_unavailable);
    return g_test_run();
}
