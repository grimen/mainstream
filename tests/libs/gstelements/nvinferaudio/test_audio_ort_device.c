/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvinferaudio ORT execution provider branch and device-memory
 * score copy (copy_scores with tensor->device != 0).
 */
#include "gstnvdsmeta.h"
#include "gstnvinferaudio.h"
#include "nvds_audio_meta.h"
#include "nvinfer_mock_mgx.h"
#include "nvinferserver_ort.h"
#include "provider.h"
#include <dlfcn.h>
#include <glib/gstdio.h>
#include <gst/check/gstharness.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define RATE 8000u
#define FRAME 1024u
#define HOP 512u
#define TRANSFORM                                                                                  \
    "melsdb,fft_length=256,hop_size=128,num_mels=16,sample_rate=8000,dsp_window=hann,"             \
    "frontend=librosa"

/* ---- ORT & HIP boundary wraps ------------------------------------------- */
static int g_ort_mode; /* 0=disabled, 1=succeed on 2nd name, 2=fail all names */
static int g_ort_closed;
static int g_ort_sentinel;
static int g_device_mode; /* 0=host, 1=device copy ok, 2=device hipMemcpy fail */
static int g_force_so6;   /* fail libamdhip64.so so libamdhip64.so.6 fallback runs */
static int g_hip_sentinel;
static int g_hip_fail;

NvInferServerOrt *__real_nvinferserver_ort_open(const char *onnx);
NvInferServerOrt *__wrap_nvinferserver_ort_open(const char *onnx);
NvInferServerOrt *__wrap_nvinferserver_ort_open(const char *onnx)
{
    (void)onnx;
    if (g_ort_mode > 0)
        return (NvInferServerOrt *)&g_ort_sentinel;
    return NULL;
}

void __real_nvinferserver_ort_close(NvInferServerOrt *s);
void __wrap_nvinferserver_ort_close(NvInferServerOrt *s);
void __wrap_nvinferserver_ort_close(NvInferServerOrt *s)
{
    if (s == (NvInferServerOrt *)&g_ort_sentinel) {
        g_ort_closed++;
        return;
    }
    __real_nvinferserver_ort_close(s);
}

gboolean __real_nvinferserver_ort_run(NvInferServerOrt *s, const float *in, const int64_t *shape,
                                      int32_t shape_len, const char *in_name, float **out,
                                      int64_t *oshape, int32_t *oshape_len, size_t *nelem);
gboolean __wrap_nvinferserver_ort_run(NvInferServerOrt *s, const float *in, const int64_t *shape,
                                      int32_t shape_len, const char *in_name, float **out,
                                      int64_t *oshape, int32_t *oshape_len, size_t *nelem);
gboolean __wrap_nvinferserver_ort_run(NvInferServerOrt *s, const float *in, const int64_t *shape,
                                      int32_t shape_len, const char *in_name, float **out,
                                      int64_t *oshape, int32_t *oshape_len, size_t *nelem)
{
    if (s == (NvInferServerOrt *)&g_ort_sentinel) {
        (void)in;
        (void)shape;
        (void)shape_len;
        if (g_ort_mode == 1 && in_name && strcmp(in_name, "input.1") == 0) {
            float *buf = (float *)g_malloc(3 * sizeof(float));
            buf[0] = 0.05f;
            buf[1] = 0.85f;
            buf[2] = 0.10f;
            *out = buf;
            oshape[0] = 1;
            oshape[1] = 3;
            *oshape_len = 2;
            *nelem = 3;
            return TRUE;
        }
        return FALSE;
    }
    return __real_nvinferserver_ort_run(s, in, shape, shape_len, in_name, out, oshape, oshape_len,
                                        nelem);
}

ProviderStatus __real_provider_run(ProviderCtx *ctx, ProviderProgram *prog,
                                   const ProviderTensor *inputs, int32_t n_inputs,
                                   ProviderTensor **outputs, int32_t *n_outputs);
ProviderStatus __wrap_provider_run(ProviderCtx *ctx, ProviderProgram *prog,
                                   const ProviderTensor *inputs, int32_t n_inputs,
                                   ProviderTensor **outputs, int32_t *n_outputs);
ProviderStatus __wrap_provider_run(ProviderCtx *ctx, ProviderProgram *prog,
                                   const ProviderTensor *inputs, int32_t n_inputs,
                                   ProviderTensor **outputs, int32_t *n_outputs)
{
    ProviderStatus st = __real_provider_run(ctx, prog, inputs, n_inputs, outputs, n_outputs);
    if (st == NV_PROV_OK && g_device_mode > 0 && outputs && *outputs && n_outputs && *n_outputs > 0)
        (*outputs)[0].device = 1;
    return st;
}

static int stub_hip_memcpy(void *dst, const void *src, size_t bytes, int kind)
{
    (void)kind;
    if (g_hip_fail || !dst || !src)
        return 1;
    memcpy(dst, src, bytes);
    return 0;
}

void *__real_dlopen(const char *file, int mode);
void *__wrap_dlopen(const char *file, int mode);
void *__wrap_dlopen(const char *file, int mode)
{
    if (g_device_mode > 0 && file) {
        if (g_force_so6 && strcmp(file, "libamdhip64.so") == 0)
            return NULL;
        if (strcmp(file, "libamdhip64.so") == 0 || strcmp(file, "libamdhip64.so.6") == 0)
            return &g_hip_sentinel;
    }
    return __real_dlopen(file, mode);
}

void *__real_dlsym(void *handle, const char *name);
void *__wrap_dlsym(void *handle, const char *name);
void *__wrap_dlsym(void *handle, const char *name)
{
    if (handle == &g_hip_sentinel && name && strcmp(name, "hipMemcpy") == 0)
        return (void *)(uintptr_t)stub_hip_memcpy;
    return __real_dlsym(handle, name);
}

/* ---- helpers ------------------------------------------------------------ */
typedef struct {
    NvBufAudio audio;
    NvBufAudioParams entries[1];
} Batch;

static void release_audio_batch(gpointer data, gpointer user_data)
{
    (void)user_data;
    nvds_destroy_audio_batch_meta(data);
}

static GstBuffer *make_audio_buf(Batch *b, gint16 *pcm)
{
    memset(b, 0, sizeof *b);
    b->entries[0].dataPtr = pcm;
    b->entries[0].dataSize = FRAME * sizeof(gint16);
    b->entries[0].sourceId = 0;
    b->entries[0].channels = 1;
    b->entries[0].rate = RATE;
    b->entries[0].bpf = 2;
    b->entries[0].format = NVBUF_AUDIO_S16LE;
    b->entries[0].layout = NVBUF_AUDIO_INTERLEAVED;
    b->audio.numFilled = 1;
    b->audio.batchSize = 1;
    b->audio.audioBuffers = b->entries;

    GstBuffer *buf = gst_buffer_new_memdup(&b->audio, sizeof b->audio);
    NvDsBatchMeta *batch = nvds_create_audio_batch_meta(1);
    NvDsAudioFrameMeta *fm = nvds_acquire_audio_frame_meta_from_pool(batch);
    fm->source_id = 0;
    fm->batch_id = 0;
    nvds_add_audio_frame_meta_to_audio_batch(batch, fm);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, NULL, release_audio_batch);
    m->meta_type = NVDS_BATCH_GST_META;
    return buf;
}

static GstHarness *start_harness(const char *cfg)
{
    GstElement *e = g_object_new(GST_TYPE_NVINFERAUDIO, NULL);
    GstStructure *t = gst_structure_from_string(TRANSFORM, NULL);
    g_object_set(e, "config-file-path", cfg, "audio-transform", t, "audio-framesize", FRAME,
                 "audio-hopsize", HOP, NULL);
    gst_structure_free(t);
    GstHarness *h = gst_harness_new_with_element(e, "sink", "src");
    gst_harness_set_caps_str(h, "audio/x-raw(memory:NVMM),format=S16LE,rate=8000,channels=1",
                             "audio/x-raw(memory:NVMM),format=S16LE,rate=8000,channels=1");
    return h;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    gchar *dir = g_dir_make_tmp("nvinferaudio-ort-XXXXXX", NULL);
    g_assert_nonnull(dir);
    gchar *model = g_build_filename(dir, "audio.onnx", NULL);
    gchar *labels = g_build_filename(dir, "labels.txt", NULL);
    gchar *cfg = g_build_filename(dir, "config.txt", NULL);
    g_assert_true(g_file_set_contents(model, "standin", -1, NULL));
    g_assert_true(g_file_set_contents(labels, "silence\nsiren\ndog_bark\n", -1, NULL));
    g_assert_true(g_file_set_contents(cfg,
                                      "[property]\nonnx-file=audio.onnx\nlabelfile-path=labels."
                                      "txt\nbatch-size=1\nnetwork-type=1\n",
                                      -1, NULL));

    gint16 pcm[FRAME];
    for (guint i = 0; i < FRAME; ++i)
        pcm[i] = (gint16)(12000.0 * ((i & 7) - 3) / 4.0);
    Batch b;

    /* 1. ORT path succeeds on alternate input name "input.1". */
    g_ort_mode = 1;
    g_ort_closed = 0;
    GstHarness *h = start_harness(cfg);
    g_assert_cmpint(gst_harness_push(h, make_audio_buf(&b, pcm)), ==, GST_FLOW_OK);
    GstBuffer *out = gst_harness_pull(h);
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
    NvDsAudioFrameMeta *fm = (NvDsAudioFrameMeta *)bm->frame_meta_list->data;
    g_assert_cmpstr(fm->class_label, ==, "siren");
    gst_buffer_unref(out);
    gst_harness_teardown(h);
    g_assert_cmpint(g_ort_closed, ==, 1);

    /* 2. ORT path fails all candidate input names -> GST_FLOW_ERROR. */
    g_ort_mode = 2;
    h = start_harness(cfg);
    g_assert_cmpint(gst_harness_push(h, make_audio_buf(&b, pcm)), ==, GST_FLOW_ERROR);
    gst_harness_teardown(h);
    g_ort_mode = 0;

    /* 3. MIGraphX provider returning device tensor: libamdhip64.so.6 fallback + hipMemcpy error,
     * then hipMemcpy success. */
    const gfloat scores[3] = {0.05f, 0.10f, 0.90f};
    int64_t shape[2] = {1, 3};
    mock_reset();
    mock_output("output", shape, 2, scores, sizeof scores, NV_PROV_FLOAT);
    g_device_mode = 1;
    g_force_so6 = 1;
    g_hip_fail = 1;
    h = start_harness(cfg);
    g_assert_cmpint(gst_harness_push(h, make_audio_buf(&b, pcm)), ==, GST_FLOW_ERROR);
    gst_harness_teardown(h);

    g_hip_fail = 0;
    h = start_harness(cfg);
    g_assert_cmpint(gst_harness_push(h, make_audio_buf(&b, pcm)), ==, GST_FLOW_OK);
    out = gst_harness_pull(h);
    bm = gst_buffer_get_nvds_batch_meta(out);
    fm = (NvDsAudioFrameMeta *)bm->frame_meta_list->data;
    g_assert_cmpstr(fm->class_label, ==, "dog_bark");
    gst_buffer_unref(out);
    gst_harness_teardown(h);

    mock_reset();
    g_remove(cfg);
    g_remove(labels);
    g_remove(model);
    g_rmdir(dir);
    g_free(cfg);
    g_free(labels);
    g_free(model);
    g_free(dir);
    printf("nvinferaudio ort+device: ok\n");
    return 0;
}
