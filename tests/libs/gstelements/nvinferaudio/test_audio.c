/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "audio_mel.h"
#include "audio_window.h"
#include "audio_classifier_meta.h"
#include "gstnvinferaudio.h"
#include <math.h>
#include <string.h>
static void test_props(void)
{
    GstElement *e = g_object_new(GST_TYPE_NVINFERAUDIO, NULL);
    g_assert_nonnull(e);
    GParamSpec *p = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "audio-transform");
    g_assert_nonnull(p);
    g_assert_cmpuint(G_PARAM_SPEC_VALUE_TYPE(p), ==, GST_TYPE_STRUCTURE);
    const char *keys[] = {"config-file-path", "unique-id",     "batch-size",
                          "audio-framesize",  "audio-hopsize", NULL};
    for (guint i = 0; keys[i]; ++i)
        g_assert_nonnull(g_object_class_find_property(G_OBJECT_GET_CLASS(e), keys[i]));
    GstStructure *s =
        gst_structure_from_string("melsdb,fft_length=(int)8,hop_size=(int)4,num_mels=(int)3,sample_"
                                  "rate=(int)8000,dsp_window=(string)hann",
                                  NULL);
    g_object_set(e, "audio-transform", s, "audio-framesize", 8000u, "audio-hopsize", 2000u, NULL);
    GstStructure *out = NULL;
    g_object_get(e, "audio-transform", &out, NULL);
    g_assert_nonnull(out);
    g_assert_cmpstr(gst_structure_get_name(out), ==, "melsdb");
    gst_structure_free(out);
    gst_structure_free(s);
    GstPadTemplate *sink = gst_element_class_get_pad_template(GST_ELEMENT_GET_CLASS(e), "sink");
    GstPadTemplate *src = gst_element_class_get_pad_template(GST_ELEMENT_GET_CLASS(e), "src");
    GstCaps *raw = gst_caps_from_string("audio/x-raw,format=S16LE,rate=8000,channels=1");
    GstCaps *batched =
        gst_caps_from_string("audio/x-raw(memory:NVMM),format=S16LE,rate=8000,channels=1");
    g_assert_false(gst_caps_can_intersect(gst_pad_template_get_caps(sink), raw));
    g_assert_false(gst_caps_can_intersect(gst_pad_template_get_caps(src), raw));
    g_assert_true(gst_caps_can_intersect(gst_pad_template_get_caps(sink), batched));
    g_assert_true(gst_caps_can_intersect(gst_pad_template_get_caps(src), batched));
    gst_caps_unref(raw);
    gst_caps_unref(batched);
    gst_object_unref(e);
}
static void test_mel(void)
{
    AudioMelConfig c;
    audio_mel_config_init(&c);
    GstStructure *s = gst_structure_from_string(
        "melsdb,fft_length=(int)8,hop_size=(int)4,num_mels=(int)3,sample_rate=(int)8000,dsp_window="
        "(string)none,p2db_ref=(float)1.0,p2db_min_power=(float)0.0,p2db_top_db=(float)80.0",
        NULL);
    g_assert_true(audio_mel_config_parse(&c, s));
    gst_structure_free(s);
    s = gst_structure_from_string(
        "melsdb,fft_length=8,hop_size=4,num_mels=3,sample_rate=8000,dsp_window=hann,p2db_ref=("
        "float)1.0,p2db_min_power=(float)0.0,p2db_top_db=(float)80.0",
        NULL);
    g_assert_true(audio_mel_config_parse(&c, s));
    gst_structure_free(s);
    gint16 samples[12] = {0, 8192, 16384, 8192, 0, -8192, -16384, -8192, 0, 8192, 16384, 8192};
    NvBufAudioParams a = {.layout = NVBUF_AUDIO_INTERLEAVED,
                          .format = NVBUF_AUDIO_S16LE,
                          .channels = 1,
                          .rate = 8000,
                          .bpf = 2,
                          .dataSize = sizeof samples,
                          .dataPtr = samples};
    guint frames = 0;
    gfloat *mel = audio_mel_transform(&a, &c, &frames);
    g_assert_nonnull(mel);
    g_assert_cmpuint(frames, ==, 2);
    for (guint i = 0; i < 6; ++i)
        g_assert_true(isfinite(mel[i]));
    g_free(mel);
    a.rate = 44100;
    g_assert_null(audio_mel_transform(&a, &c, &frames));
    gfloat f32[8] = {0, 0.25f, 0.5f, 0.25f, 0, -0.25f, -0.5f, -0.25f};
    a = (NvBufAudioParams){.layout = NVBUF_AUDIO_INTERLEAVED,
                           .format = NVBUF_AUDIO_F32LE,
                           .channels = 0x40000000u,
                           .rate = 8000,
                           .bpf = 4,
                           .dataSize = sizeof f32,
                           .dataPtr = f32};
    /* Multiplying channels by four in guint wraps to zero. The old validator
     * accepted this stack buffer and read well past it. */
    g_assert_null(audio_mel_transform(&a, &c, &frames));
    g_assert_cmpuint(frames, ==, 0);
    a.channels = 1;
    mel = audio_mel_transform(&a, &c, &frames);
    g_assert_nonnull(mel);
    g_assert_cmpuint(frames, ==, 1);
    g_free(mel);
}
static void test_mel_model_layout(void)
{
    /* The public SONYC sample's 10 s frame has a 635 x 128 model view.
     * Exercise the same final partial-hop rule with a small independent
     * signal, and require contiguous frequency bins for each time frame. */
    AudioMelConfig c;
    audio_mel_config_init(&c);
    c.fft_length = 8;
    c.hop_size = 4;
    c.num_mels = 3;
    c.sample_rate = 8000;
    c.window = 0;
    gint16 samples[13] = {0, 8192, 16384, 8192, 0, -8192, -16384, -8192, 0, 8192, 16384, 8192, 0};
    NvBufAudioParams a = {.layout = NVBUF_AUDIO_INTERLEAVED,
                          .format = NVBUF_AUDIO_S16LE,
                          .channels = 1,
                          .rate = 8000,
                          .bpf = 2,
                          .dataSize = sizeof samples,
                          .dataPtr = samples};
    guint frames = 0;
    gfloat *mel = audio_mel_transform(&a, &c, &frames);
    g_assert_nonnull(mel);
    g_assert_cmpuint(frames, ==, 3);
    a.dataSize = 8 * sizeof(gint16);
    gfloat *first = audio_mel_transform(&a, &c, &frames);
    g_assert_nonnull(first);
    g_assert_cmpuint(frames, ==, 1);
    for (guint m = 0; m < c.num_mels; ++m)
        g_assert_cmpfloat_with_epsilon(mel[m], first[m], 0.001f);
    g_free(first);
    g_free(mel);
}
static void test_meta(void)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsAudioFrameMeta frame = {0};
    frame.base_meta.batch_meta = batch;
    gchar *labels[] = {"silence", "traffic"};
    gfloat scores[] = {0.1f, 0.9f};
    audio_classifier_attach(batch, &frame, 7, 0.4f, labels, 2, scores, 2);
    g_assert_true(frame.bInferDone);
    g_assert_cmpint(frame.class_id, ==, 1);
    g_assert_cmpstr(frame.class_label, ==, "traffic");
    NvDsClassifierMeta *cm = frame.classifier_meta_list->data;
    g_assert_cmpint(cm->unique_component_id, ==, 7);
    NvDsLabelInfo *li = cm->label_info_list->data;
    g_assert_cmpstr(li->result_label, ==, "traffic");
    nvds_clear_label_info_meta_list(cm, cm->label_info_list);
    cm->label_info_list = NULL;
    nvds_clear_meta_list(batch, frame.classifier_meta_list, batch->classifier_meta_pool);
    nvds_destroy_batch_meta(batch);
    batch = nvds_create_batch_meta(1);
    memset(&frame, 0, sizeof frame);
    frame.base_meta.batch_meta = batch;
    audio_classifier_attach(batch, &frame, 7, 0.95f, labels, 2, scores, 2);
    g_assert_true(frame.bInferDone);
    g_assert_null(frame.classifier_meta_list);
    nvds_destroy_batch_meta(batch);
}
static void test_window(void)
{
    AudioWindow *w = audio_window_new();
    gint16 a[3] = {1, 2, 3}, b[3] = {4, 5, 6};
    NvBufAudioParams p = {.format = NVBUF_AUDIO_S16LE,
                          .layout = NVBUF_AUDIO_INTERLEAVED,
                          .channels = 1,
                          .rate = 8000,
                          .bpf = 2,
                          .dataSize = sizeof a,
                          .dataPtr = a},
                     out;
    g_assert_false(audio_window_push(w, &p, 4, 2, &out));
    p.dataPtr = b;
    g_assert_true(audio_window_push(w, &p, 4, 2, &out));
    g_assert_cmpuint(out.dataSize, ==, 8);
    g_assert_cmpint(((gint16 *)out.dataPtr)[0], ==, 1);
    g_assert_cmpint(((gint16 *)out.dataPtr)[3], ==, 4);
    audio_window_advance(w, 2);
    gint16 c[1] = {7};
    p.dataPtr = c;
    p.dataSize = sizeof c;
    g_assert_true(audio_window_push(w, &p, 4, 2, &out));
    g_assert_cmpint(((gint16 *)out.dataPtr)[0], ==, 3);
    audio_window_free(w);
}
static void test_multiple_windows_in_chunk(void)
{
    /* A mux may deliver several overlapping inference windows in one batch. */
    AudioWindow *w = audio_window_new();
    gint16 samples[9] = {1, 2, 3, 4, 5, 6, 7, 8, 9};
    NvBufAudioParams in = {.format = NVBUF_AUDIO_S16LE,
                           .layout = NVBUF_AUDIO_INTERLEAVED,
                           .channels = 1,
                           .rate = 8000,
                           .bpf = 2,
                           .dataSize = sizeof samples,
                           .dataPtr = samples},
                     out;
    g_assert_true(audio_window_push(w, &in, 4, 2, &out));
    for (gint first = 1; first <= 5; first += 2) {
        g_assert_cmpint(((gint16 *)out.dataPtr)[0], ==, first);
        g_assert_cmpint(((gint16 *)out.dataPtr)[3], ==, first + 3);
        audio_window_advance(w, 2);
        if (first < 5)
            g_assert_true(audio_window_view(w, 4, &out));
    }
    g_assert_false(audio_window_view(w, 4, &out));
    audio_window_free(w);
}
int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/nvinferaudio/props", test_props);
    g_test_add_func("/nvinferaudio/mel", test_mel);
    g_test_add_func("/nvinferaudio/mel_model_layout", test_mel_model_layout);
    g_test_add_func("/nvinferaudio/meta", test_meta);
    g_test_add_func("/nvinferaudio/window", test_window);
    g_test_add_func("/nvinferaudio/multiple_windows_in_chunk", test_multiple_windows_in_chunk);
    return g_test_run();
}
