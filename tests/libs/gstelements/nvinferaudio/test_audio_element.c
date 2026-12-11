/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * The nvinferaudio element on the CPU. The shipped MIGraphX provider runs
 * with a stand-in MgxApi installed through its mgx_set_api() test hook
 * (tests/libs/gstelements/nvinfer/nvinfer_mock_mgx.c): it replaces only the
 * compiled graph and returns fixed scores. No GPU, HIP or ONNX Runtime
 * device is faked.
 *
 * Expected behaviour comes from the public Gst-nvinferaudio documentation
 * and the Apache deepstream-audio / PyServiceMaker audio samples:
 *  - config-file-path is a Gst-nvinfer INI (onnx-file, labelfile-path,
 *    batch-size, gie-unique-id); [class-attrs-all] threshold is the classifier
 *    threshold; unique-id and batch-size properties override the file.
 *  - audio-framesize / audio-hopsize: one inference per framesize-sample
 *    window of a source, windows hopsize samples apart.
 *  - audio-transform melsdb with frontend=librosa: the model input is the
 *    [1, 1, frames, num_mels] log-mel tensor, frames = 1 + framesize // hop.
 *  - Input: NvBufAudio batch from nvstreammux with an NVDS_AUDIO_BATCH_META
 *    NvDsBatchMeta; output: the same buffer, with NvDsClassifierMeta /
 *    NvDsLabelInfo on each NvDsAudioFrameMeta whose best score is above the
 *    threshold. A malformed batch or a failed inference is a flow error.
 */
#include "audio_mel.h"
#include "gstnvdsmeta.h"
#include "gstnvinferaudio.h"
#include "nvds_audio_meta.h"
#include "nvinfer_mock_mgx.h"
#include <dlfcn.h>
#include <glib/gstdio.h>
#include <gst/check/gstharness.h>
#include <math.h>
#include <string.h>

#define RATE 8000u
#define FRAME 1024u
#define HOP 512u
#define TRANSFORM                                                                                  \
    "melsdb,fft_length=256,hop_size=128,num_mels=16,sample_rate=8000,dsp_window=hann,"             \
    "frontend=librosa"

static gchar *g_dir;

static gchar *write_config(const char *extra_property, const char *class_attrs)
{
    gchar *model = g_build_filename(g_dir, "audio.onnx", NULL);
    gchar *labels = g_build_filename(g_dir, "labels.txt", NULL);
    g_assert_true(g_file_set_contents(model, "not a real graph", -1, NULL));
    g_assert_true(g_file_set_contents(labels, "silence\nsiren\ndog_bark\n", -1, NULL));
    gchar *text =
        g_strdup_printf("[property]\nonnx-file=audio.onnx\nlabelfile-path=labels.txt\n"
                        "batch-size=1\ngie-unique-id=5\nnetwork-type=1\n%s\n%s",
                        extra_property ? extra_property : "", class_attrs ? class_attrs : "");
    gchar *path = g_build_filename(g_dir, "config.txt", NULL);
    g_assert_true(g_file_set_contents(path, text, -1, NULL));
    g_free(text);
    g_free(model);
    g_free(labels);
    return path;
}

static void set_scores(const gfloat *scores, guint n)
{
    mock_reset();
    int64_t shape[2] = {1, n};
    mock_output("output", shape, 2, scores, n * sizeof(gfloat), NV_PROV_FLOAT);
}

static GstElement *make_element(const char *config)
{
    GstElement *e = g_object_new(GST_TYPE_NVINFERAUDIO, NULL);
    GstStructure *t = gst_structure_from_string(TRANSFORM, NULL);
    g_object_set(e, "config-file-path", config, "audio-transform", t, "audio-framesize", FRAME,
                 "audio-hopsize", HOP, NULL);
    gst_structure_free(t);
    return e;
}

static GstHarness *harness_for(GstElement *e)
{
    GstHarness *h = gst_harness_new_with_element(e, "sink", "src");
    gst_harness_set_caps_str(h, "audio/x-raw(memory:NVMM),format=S16LE,rate=8000,channels=1",
                             "audio/x-raw(memory:NVMM),format=S16LE,rate=8000,channels=1");
    return h;
}

/* One mux batch: entries[i] belongs to frame i (source_id = sourceId). */
typedef struct {
    NvBufAudio audio;
    NvBufAudioParams entries[4];
} Batch;

static gpointer copy_audio_batch(gpointer data, gpointer user_data)
{
    (void)data;
    (void)user_data;
    return NULL;
}
static void release_audio_batch(gpointer data, gpointer user_data)
{
    (void)user_data;
    nvds_destroy_audio_batch_meta(data);
}
static void release_video_batch(gpointer data, gpointer user_data)
{
    (void)user_data;
    nvds_destroy_batch_meta(data);
}

static GstBuffer *batch_buffer(Batch *b, guint n, guint n_frames, gboolean audio_meta,
                               gsize mem_size)
{
    b->audio.numFilled = n;
    b->audio.batchSize = 4;
    b->audio.audioBuffers = b->entries;
    GstBuffer *buf = gst_buffer_new_memdup(&b->audio, mem_size);
    if (n_frames == G_MAXUINT)
        return buf;
    NvDsBatchMeta *batch = audio_meta ? nvds_create_audio_batch_meta(4) : nvds_create_batch_meta(4);
    for (guint i = 0; i < n_frames; ++i) {
        NvDsAudioFrameMeta *f = nvds_acquire_audio_frame_meta_from_pool(batch);
        f->source_id = b->entries[i].sourceId;
        f->batch_id = i;
        nvds_add_audio_frame_meta_to_audio_batch(batch, f);
    }
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, copy_audio_batch,
                                           audio_meta ? release_audio_batch : release_video_batch);
    m->meta_type = NVDS_BATCH_GST_META;
    return buf;
}

static NvBufAudioParams s16(gint16 *data, guint samples, guint source)
{
    return (NvBufAudioParams){.layout = NVBUF_AUDIO_INTERLEAVED,
                              .format = NVBUF_AUDIO_S16LE,
                              .channels = 1,
                              .rate = RATE,
                              .bpf = 2,
                              .dataSize = samples * 2,
                              .dataPtr = data,
                              .sourceId = source};
}

static gint16 *ramp_tone(guint n)
{
    /* A chirp, so every window has different features. */
    gint16 *v = g_new(gint16, n);
    for (guint i = 0; i < n; ++i) {
        double t = (double)i / RATE;
        v[i] = (gint16)lrint(12000.0 * sin(2 * G_PI * (200.0 + 150.0 * t) * t));
    }
    return v;
}

static NvDsAudioFrameMeta *frame_at(GstBuffer *buf, guint i)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    g_assert_nonnull(batch);
    return g_list_nth_data(batch->frame_meta_list, i);
}

/* framesize 1024 / hopsize 512 over 4096 + 512 samples of one source:
 * (4096 - 1024) / 512 + 1 = 7 windows from the first chunk, one more from
 * the second. Each window's model input is the log-mel of exactly the
 * samples [k * hop, k * hop + framesize), shaped [1, 1, 9, 16]. The best
 * label above [class-attrs-all] threshold lands on the frame, tagged with
 * gie-unique-id. */
static void test_windows_and_labels(void)
{
    gchar *config = write_config(NULL, "[class-attrs-all]\nthreshold=0.4\n");
    const gfloat scores[3] = {0.1f, 0.7f, 0.2f};
    set_scores(scores, 3);
    GstElement *e = make_element(config);
    GstHarness *h = harness_for(e);
    const guint total = 4096 + 512;
    gint16 *pcm = ramp_tone(total);
    Batch b = {0};
    b.entries[0] = s16(pcm, 4096, 0);
    GstBuffer *in = batch_buffer(&b, 1, 1, TRUE, sizeof b.audio);
    g_assert_cmpint(gst_harness_push(h, in), ==, GST_FLOW_OK);
    GstBuffer *out = gst_harness_pull(h);
    g_assert_true(out == in); /* the original audio batch is forwarded */
    g_assert_cmpint(g_mock.runs, ==, 7);
    g_assert_cmpint(g_mock.in_rank, ==, 4);
    g_assert_cmpint(g_mock.in_shape[0], ==, 1);
    g_assert_cmpint(g_mock.in_shape[1], ==, 1);
    g_assert_cmpint(g_mock.in_shape[2], ==, 1 + FRAME / 128);
    g_assert_cmpint(g_mock.in_shape[3], ==, 16);
    NvDsAudioFrameMeta *f = frame_at(out, 0);
    g_assert_true(f->bInferDone);
    g_assert_cmpint(f->class_id, ==, 1);
    g_assert_cmpstr(f->class_label, ==, "siren");
    g_assert_cmpfloat_with_epsilon(f->confidence, 0.7f, 1e-6f);
    g_assert_nonnull(f->classifier_meta_list);
    NvDsClassifierMeta *cm = f->classifier_meta_list->data;
    g_assert_cmpint(cm->unique_component_id, ==, 5);
    NvDsLabelInfo *li = cm->label_info_list->data;
    g_assert_cmpstr(li->result_label, ==, "siren");
    g_assert_cmpuint(li->num_classes, ==, 3);
    gst_buffer_unref(out);

    /* Window 7 = samples [3584, 4608): 512 buffered + the next 512. */
    b.entries[0] = s16(pcm + 4096, 512, 0);
    in = batch_buffer(&b, 1, 1, TRUE, sizeof b.audio);
    g_assert_cmpint(gst_harness_push(h, in), ==, GST_FLOW_OK);
    gst_buffer_unref(gst_harness_pull(h));
    g_assert_cmpint(g_mock.runs, ==, 8);
    AudioMelConfig c;
    audio_mel_config_init(&c);
    GstStructure *t = gst_structure_from_string(TRANSFORM, NULL);
    g_assert_true(audio_mel_config_parse(&c, t));
    gst_structure_free(t);
    NvBufAudioParams last = s16(pcm + 7 * HOP, FRAME, 0);
    guint frames = 0;
    gfloat *want = audio_mel_transform(&last, &c, &frames);
    g_assert_nonnull(want);
    g_assert_cmpuint(g_mock.in_count, ==, frames * 16);
    for (guint i = 0; i < frames * 16; ++i)
        g_assert_cmpfloat_with_epsilon(g_mock.in_data[i], want[i], 1e-4f);
    g_free(want);
    gst_harness_teardown(h);
    g_free(pcm);
    g_free(config);
}

/* Below threshold: inference ran, no label. unique-id property overrides
 * gie-unique-id; batch-size property admits two sources, each with its
 * own windows. */
static void test_threshold_batch_and_sources(void)
{
    gchar *config = write_config(NULL, "[class-attrs-all]\nthreshold=0.8\n");
    const gfloat low[3] = {0.1f, 0.7f, 0.2f};
    set_scores(low, 3);
    GstElement *e = make_element(config);
    g_object_set(e, "unique-id", 9u, NULL);
    GstHarness *h = harness_for(e);
    gint16 *pcm = ramp_tone(FRAME);
    Batch b = {0};
    b.entries[0] = s16(pcm, FRAME, 0);
    b.entries[1] = s16(pcm, FRAME, 1);
    /* gie batch-size=1 in the file: two filled entries are refused. */
    GstBuffer *in = batch_buffer(&b, 2, 2, TRUE, sizeof b.audio);
    g_assert_cmpint(gst_harness_push(h, in), ==, GST_FLOW_ERROR);
    gst_harness_teardown(h);

    e = make_element(config);
    g_object_set(e, "unique-id", 9u, "batch-size", 2u, NULL);
    h = harness_for(e);
    in = batch_buffer(&b, 1, 1, TRUE, sizeof b.audio);
    g_assert_cmpint(gst_harness_push(h, in), ==, GST_FLOW_OK);
    GstBuffer *out = gst_harness_pull(h);
    NvDsAudioFrameMeta *f = frame_at(out, 0);
    g_assert_true(f->bInferDone);
    g_assert_null(f->classifier_meta_list);
    gst_buffer_unref(out);
    g_assert_cmpint(g_mock.runs, ==, 1);

    const gfloat high[3] = {0.05f, 0.05f, 0.9f};
    set_scores(high, 3);
    /* A new source 2 gets half a window, source 1 a whole one. (Source 0
     * still holds framesize - hopsize samples and is not in this batch.) */
    b.entries[0] = s16(pcm, FRAME / 2, 2);
    b.entries[1] = s16(pcm, FRAME, 1);
    in = batch_buffer(&b, 2, 2, TRUE, sizeof b.audio);
    g_assert_cmpint(gst_harness_push(h, in), ==, GST_FLOW_OK);
    out = gst_harness_pull(h);
    g_assert_cmpint(g_mock.runs, ==, 1);
    g_assert_false(frame_at(out, 0)->bInferDone);
    f = frame_at(out, 1);
    g_assert_cmpstr(f->class_label, ==, "dog_bark");
    NvDsClassifierMeta *cm = f->classifier_meta_list->data;
    g_assert_cmpint(cm->unique_component_id, ==, 9);
    gst_buffer_unref(out);
    gst_harness_teardown(h);
    g_free(pcm);
    g_free(config);
}

/* Malformed batches are flow errors: no batch meta, a video batch meta,
 * memory too small for NvBufAudio, numFilled above batchSize, no entry
 * array, or fewer frame metas than entries. */
static void test_malformed_batches(void)
{
    gchar *config = write_config("batch-size=4", NULL);
    const gfloat scores[2] = {0.6f, 0.4f};
    set_scores(scores, 2);
    GstHarness *h = harness_for(make_element(config));
    gint16 pcm[FRAME] = {0};
    Batch b = {0};
    b.entries[0] = s16(pcm, FRAME, 0);
    g_assert_cmpint(gst_harness_push(h, batch_buffer(&b, 1, G_MAXUINT, TRUE, sizeof b.audio)), ==,
                    GST_FLOW_ERROR);
    g_assert_cmpint(gst_harness_push(h, batch_buffer(&b, 1, 0, FALSE, sizeof b.audio)), ==,
                    GST_FLOW_ERROR);
    g_assert_cmpint(gst_harness_push(h, batch_buffer(&b, 1, 1, TRUE, sizeof b.audio - 1)), ==,
                    GST_FLOW_ERROR);
    GstBuffer *in = batch_buffer(&b, 1, 1, TRUE, sizeof b.audio);
    GstMapInfo map;
    g_assert_true(gst_buffer_map(in, &map, GST_MAP_WRITE));
    ((NvBufAudio *)map.data)->batchSize = 0;
    gst_buffer_unmap(in, &map);
    g_assert_cmpint(gst_harness_push(h, in), ==, GST_FLOW_ERROR);
    in = batch_buffer(&b, 1, 1, TRUE, sizeof b.audio);
    g_assert_true(gst_buffer_map(in, &map, GST_MAP_WRITE));
    ((NvBufAudio *)map.data)->audioBuffers = NULL;
    gst_buffer_unmap(in, &map);
    g_assert_cmpint(gst_harness_push(h, in), ==, GST_FLOW_ERROR);
    b.entries[1] = s16(pcm, FRAME, 1);
    g_assert_cmpint(gst_harness_push(h, batch_buffer(&b, 2, 1, TRUE, sizeof b.audio)), ==,
                    GST_FLOW_ERROR);
    g_assert_cmpint(g_mock.runs, ==, 0);

    /* An entry the transform cannot use (rate differs from the
     * audio-transform sample_rate) is skipped, not an error. */
    b.entries[0] = s16(pcm, FRAME, 0);
    b.entries[0].rate = 16000;
    in = batch_buffer(&b, 1, 1, TRUE, sizeof b.audio);
    g_assert_cmpint(gst_harness_push(h, in), ==, GST_FLOW_OK);
    GstBuffer *out = gst_harness_pull(h);
    g_assert_false(frame_at(out, 0)->bInferDone);
    gst_buffer_unref(out);
    g_assert_cmpint(g_mock.runs, ==, 0);
    gst_harness_teardown(h);
    g_free(config);
}

static gboolean error_posted(GstBus *bus, const char *needle)
{
    gboolean found = FALSE;
    GstMessage *m;
    while ((m = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR))) {
        GError *err = NULL;
        gst_message_parse_error(m, &err, NULL);
        if (strstr(err->message, needle))
            found = TRUE;
        g_error_free(err);
        gst_message_unref(m);
    }
    return found;
}

/* The model is tried under the common input names; when it binds none of
 * them, returns an empty or data-less output, or cannot compile, the buffer fails
 * with an element error. */
static void test_model_binding_and_failures(void)
{
    gchar *config = write_config(NULL, NULL);
    const gfloat scores[2] = {0.6f, 0.4f};
    gint16 pcm[FRAME] = {0};
    Batch b = {0};
    b.entries[0] = s16(pcm, FRAME, 0);

    set_scores(scores, 2);
    g_mock.accept_input = "data";
    GstHarness *h = harness_for(make_element(config));
    g_assert_cmpint(gst_harness_push(h, batch_buffer(&b, 1, 1, TRUE, sizeof b.audio)), ==,
                    GST_FLOW_OK);
    gst_buffer_unref(gst_harness_pull(h));
    g_assert_cmpstr(g_mock.in_name, ==, "data");
    gst_harness_teardown(h);

    struct {
        const char *accept;
        int64_t dim;
        int fail_precision;
        gboolean no_data;
    } cases[] = {
        {"no_such_input", 2, -1, FALSE},
        {NULL, 0, -1, FALSE},
        {NULL, 2, NV_PROV_FP32, FALSE},
        {NULL, 2, -1, TRUE},
    };
    for (guint i = 0; i < G_N_ELEMENTS(cases); ++i) {
        mock_reset();
        int64_t shape[2] = {1, cases[i].dim};
        if (cases[i].no_data)
            mock_output("output", shape, 2, NULL, 0, NV_PROV_FLOAT);
        else
            mock_output("output", shape, 2, scores, sizeof scores, NV_PROV_FLOAT);
        g_mock.accept_input = cases[i].accept;
        g_mock.fail_precision = cases[i].fail_precision;
        GstElement *e = make_element(config);
        GstBus *bus = gst_bus_new();
        gst_element_set_bus(e, bus);
        h = harness_for(e);
        g_assert_cmpint(gst_harness_push(h, batch_buffer(&b, 1, 1, TRUE, sizeof b.audio)), ==,
                        GST_FLOW_ERROR);
        g_assert_true(error_posted(bus, "audio model inference failed"));
        gst_harness_teardown(h);
        gst_object_unref(bus);
    }
    g_free(config);
}

static gboolean start_fails(GstElement *e, const char *needle)
{
    GstBus *bus = gst_bus_new();
    gst_element_set_bus(e, bus);
    gboolean failed = gst_element_set_state(e, GST_STATE_PAUSED) == GST_STATE_CHANGE_FAILURE;
    gboolean posted = error_posted(bus, needle);
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(e);
    return failed && posted;
}

/* start() refuses a missing or unreadable config, an invalid
 * audio-transform, a config without a readable ONNX model, and a provider
 * that cannot be created. */
static void test_start_failures(void)
{
    mock_reset();
    GstElement *e = g_object_new(GST_TYPE_NVINFERAUDIO, NULL);
    g_assert_true(start_fails(e, "config could not be read"));
    e = g_object_new(GST_TYPE_NVINFERAUDIO, "config-file-path", "/nonexistent/audio.txt", NULL);
    g_assert_true(start_fails(e, "config could not be read"));

    gchar *config = write_config(NULL, NULL);
    e = make_element(config);
    GstStructure *bad = gst_structure_from_string("melsdb,dsp_window=blackman", NULL);
    g_object_set(e, "audio-transform", bad, NULL);
    gst_structure_free(bad);
    g_assert_true(start_fails(e, "invalid audio-transform"));

    gchar *path = g_build_filename(g_dir, "nomodel.txt", NULL);
    g_assert_true(
        g_file_set_contents(path, "[property]\nonnx-file=missing.onnx\nbatch-size=1\n", -1, NULL));
    g_assert_true(start_fails(make_element(path), "ONNX audio model unavailable"));
    g_free(path);

    /* A compiled-program cache path the provider cannot hold. */
    gchar *long_dir = g_strnfill(600, 'x');
    g_setenv("MAINSTREAM_MXR_CACHE", long_dir, TRUE);
    g_assert_true(start_fails(make_element(config), "no audio inference provider available"));
    g_unsetenv("MAINSTREAM_MXR_CACHE");
    g_free(long_dir);
    g_free(config);
}

/* A [class-attrs-all] threshold outside [0, 1] is not a probability and is
 * ignored; the [property] classifier-threshold then applies. The element
 * can be stopped and started again with fresh windows. */
static void test_threshold_fallback_and_restart(void)
{
    gchar *config = write_config("classifier-threshold=0.5", "[class-attrs-all]\nthreshold=1.5\n");
    const gfloat scores[2] = {0.3f, 0.6f};
    set_scores(scores, 2);
    GstElement *e = make_element(config);
    gst_object_ref(e);
    GstHarness *h = harness_for(e);
    gint16 *pcm = ramp_tone(FRAME);
    Batch b = {0};
    b.entries[0] = s16(pcm, FRAME - 1, 0);
    g_assert_cmpint(gst_harness_push(h, batch_buffer(&b, 1, 1, TRUE, sizeof b.audio)), ==,
                    GST_FLOW_OK);
    gst_buffer_unref(gst_harness_pull(h));
    g_assert_cmpint(g_mock.runs, ==, 0);
    gst_harness_teardown(h);

    /* Restarted: the FRAME - 1 samples buffered before are gone. */
    g_assert_cmpint(gst_element_set_state(e, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
    GstHarness *h2 = gst_harness_new_with_element(e, "sink", "src");
    gst_harness_set_caps_str(h2, "audio/x-raw(memory:NVMM),format=S16LE,rate=8000,channels=1",
                             "audio/x-raw(memory:NVMM),format=S16LE,rate=8000,channels=1");
    b.entries[0] = s16(pcm, 1, 0);
    g_assert_cmpint(gst_harness_push(h2, batch_buffer(&b, 1, 1, TRUE, sizeof b.audio)), ==,
                    GST_FLOW_OK);
    gst_buffer_unref(gst_harness_pull(h2));
    g_assert_cmpint(g_mock.runs, ==, 0);
    b.entries[0] = s16(pcm, FRAME, 0);
    g_assert_cmpint(gst_harness_push(h2, batch_buffer(&b, 1, 1, TRUE, sizeof b.audio)), ==,
                    GST_FLOW_OK);
    GstBuffer *out = gst_harness_pull(h2);
    g_assert_cmpint(g_mock.runs, ==, 1);
    g_assert_cmpstr(frame_at(out, 0)->class_label, ==, "siren");
    gst_buffer_unref(out);
    gst_harness_teardown(h2);
    gst_object_unref(e);
    g_free(pcm);
    g_free(config);
}

/* Properties read back what was set. */
static void test_property_round_trip(void)
{
    GstElement *e = g_object_new(GST_TYPE_NVINFERAUDIO, NULL);
    GstStructure *t1 = gst_structure_from_string(TRANSFORM, NULL);
    GstStructure *t2 = gst_structure_from_string("melsdb,num_mels=64", NULL);
    g_object_set(e, "config-file-path", "a.txt", "unique-id", 3u, "batch-size", 2u,
                 "audio-framesize", 441000u, "audio-hopsize", 110250u, "audio-transform", t1, NULL);
    g_object_set(e, "config-file-path", "b.txt", "audio-transform", t2, NULL);
    gchar *path = NULL;
    guint uid = 0, bs = 0, fs = 0, hs = 0;
    GstStructure *t = NULL;
    g_object_get(e, "config-file-path", &path, "unique-id", &uid, "batch-size", &bs,
                 "audio-framesize", &fs, "audio-hopsize", &hs, "audio-transform", &t, NULL);
    g_assert_cmpstr(path, ==, "b.txt");
    g_assert_cmpuint(uid, ==, 3);
    g_assert_cmpuint(bs, ==, 2);
    g_assert_cmpuint(fs, ==, 441000);
    g_assert_cmpuint(hs, ==, 110250);
    g_assert_true(gst_structure_is_equal(t, t2));
    gst_structure_free(t);
    gst_structure_free(t1);
    gst_structure_free(t2);
    g_free(path);
    gst_object_unref(e);
}

/* GObject rule: an unknown property id is reported with a warning and
 * changes nothing. */
static void test_invalid_property_id(void)
{
    GstElement *e = g_object_new(GST_TYPE_NVINFERAUDIO, NULL);
    GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), "unique-id");
    GObjectClass *owner = g_type_class_peek(ps->owner_type);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, G_TYPE_UINT);
    g_value_set_uint(&v, 42);
    g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*invalid property id*");
    owner->set_property(G_OBJECT(e), 99, &v, ps);
    g_test_assert_expected_messages();
    guint uid = 0;
    g_object_get(e, "unique-id", &uid, NULL);
    g_assert_cmpuint(uid, ==, 1);
    g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*invalid property id*");
    owner->get_property(G_OBJECT(e), 99, &v, ps);
    g_test_assert_expected_messages();
    g_assert_cmpuint(g_value_get_uint(&v), ==, 42);
    g_value_unset(&v);
    gst_object_unref(e);
}

/* GST_PLUGIN_DEFINE also exports gst_plugin_nvinferaudio_register() for
 * applications that link the plugin and register it statically. Run in a
 * child process for the same reason as the module test. */
static void test_plugin_static(void)
{
    if (g_test_subprocess()) {
        void *dl = dlopen(NVINFERAUDIO_PLUGIN, RTLD_NOW | RTLD_LOCAL);
        g_assert_nonnull(dl);
        void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvinferaudio_register");
        g_assert_nonnull(reg);
        reg();
        GstPlugin *plugin = gst_registry_find_plugin(gst_registry_get(), "nvinferaudio");
        g_assert_nonnull(plugin);
        g_assert_null(gst_plugin_get_filename(plugin));
        gst_object_unref(plugin);
        GstElement *e = gst_element_factory_make("nvinferaudio", NULL);
        g_assert_nonnull(e);
        gst_object_unref(e);
        return;
    }
    g_test_trap_subprocess(NULL, 0, G_TEST_SUBPROCESS_DEFAULT);
    g_test_trap_assert_passed();
}

/* The plugin module registers the element under the factory name the
 * samples use. Loaded in a child process: the module carries its own copy
 * of the element type. */
static void test_plugin_module(void)
{
    if (g_test_subprocess()) {
        GError *err = NULL;
        GstPlugin *plugin = gst_plugin_load_file(NVINFERAUDIO_PLUGIN, &err);
        g_assert_no_error(err);
        g_assert_nonnull(plugin);
        g_assert_cmpstr(gst_plugin_get_name(plugin), ==, "nvinferaudio");
        g_assert_cmpstr(gst_plugin_get_license(plugin), ==, "Apache-2.0");
        GstElement *e = gst_element_factory_make("nvinferaudio", NULL);
        g_assert_nonnull(e);
        g_assert_nonnull(g_object_class_find_property(G_OBJECT_GET_CLASS(e), "audio-transform"));
        gst_object_unref(e);
        gst_object_unref(plugin);
        return;
    }
    g_test_trap_subprocess(NULL, 0, G_TEST_SUBPROCESS_DEFAULT);
    g_test_trap_assert_passed();
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_test_init(&argc, &argv, NULL);
    /* The shared nvinfer INI parser warns once that the SONYC sample's
     * [class-attrs-all] threshold key is deprecated for detectors; that
     * warning is not a failure of this element. Criticals stay fatal. */
    g_log_set_always_fatal(G_LOG_FATAL_MASK | G_LOG_LEVEL_CRITICAL);
    g_dir = g_dir_make_tmp("nvinferaudio-XXXXXX", NULL);
    g_assert_nonnull(g_dir);
    g_test_add_func("/nvinferaudio/element/windows_labels", test_windows_and_labels);
    g_test_add_func("/nvinferaudio/element/threshold_batch_sources",
                    test_threshold_batch_and_sources);
    g_test_add_func("/nvinferaudio/element/malformed", test_malformed_batches);
    g_test_add_func("/nvinferaudio/element/model_failures", test_model_binding_and_failures);
    g_test_add_func("/nvinferaudio/element/start_failures", test_start_failures);
    g_test_add_func("/nvinferaudio/element/threshold_restart", test_threshold_fallback_and_restart);
    g_test_add_func("/nvinferaudio/element/properties", test_property_round_trip);
    g_test_add_func("/nvinferaudio/element/plugin_module", test_plugin_module);
    g_test_add_func("/nvinferaudio/element/invalid_property_id", test_invalid_property_id);
    g_test_add_func("/nvinferaudio/element/plugin_static", test_plugin_static);
    int rc = g_test_run();
    const char *names[] = {"audio.onnx", "labels.txt", "config.txt", "nomodel.txt", NULL};
    for (guint i = 0; names[i]; ++i) {
        gchar *p = g_build_filename(g_dir, names[i], NULL);
        g_remove(p);
        g_free(p);
    }
    g_rmdir(g_dir);
    g_free(g_dir);
    mock_reset();
    return rc;
}
