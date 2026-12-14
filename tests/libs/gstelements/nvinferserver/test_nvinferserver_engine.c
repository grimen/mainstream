/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinferserver single-model engine on the native MIGraphX provider, with
 * the MIGraphX C API mocked (mock_mgx.c). No GPU.
 *
 * Contract (DS 9.1 Gst-nvinferserver docs, Outputs table and config):
 *   - preprocess: frames become NCHW float input scaled by
 *     normalize.scale_factor; input dims from backend inputs dims; the input
 *     tensor name from preprocess.tensor_name / backend inputs name.
 *   - output_control.output_tensor_meta attaches NvDsInferTensorMeta
 *     (NVDSINFER_TENSOR_OUTPUT_META) as frame user meta; DS meta copy
 *     duplicates it and batch release frees it.
 *   - postprocess.classification with labelfile_path attaches an object with
 *     NvDsClassifierMeta whose label is the labelfile line of the argmax.
 *   - postprocess.detection: a detector's 6 floats are left, top, width,
 *     height, score, class (triton-ensemble.patch engine note).
 *   - process_mode, interval, infer-on-gie-id and config-file-path
 *     properties (DS GObject table).
 * tiny_add.onnx is Add(A, B) -> C.
 */
#include <gst/gst.h>
#include <gst/video/video.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gstnvdsinfer.h"
#include "gstnvdsmeta.h"
#include "gstnvinferserver.h"
#include "mock_mgx.h"
#include "nvdsmeta.h"
#include "nvinferserver_cfg.h"
#include "nvinferserver_engine.h"

#ifndef NVINFERSERVER_REPO_ROOT
#define NVINFERSERVER_REPO_ROOT "."
#endif
#define TINY_ADD NVINFERSERVER_REPO_ROOT "/tests/models/tiny_add.onnx"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static char g_dir[] = "/tmp/nvinferserver-engine-XXXXXX";

/* ---- Graphs ------------------------------------------------------------- */

static int g_run_fails;
static int g_device_out;
static float g_probs[4];
static float g_det[6];
static float g_last_in[3 * 8 * 8];
static int64_t g_last_shape[4];
static char g_last_name[64];
static int g_last_n_in;

static void note_input(const ProviderTensor *in, int32_t n_in)
{
    size_t n = 1;
    g_last_n_in = n_in;
    g_strlcpy(g_last_name, in[0].name ? in[0].name : "", sizeof g_last_name);
    for (int i = 0; i < in[0].shape_len && i < 4; i++) {
        g_last_shape[i] = in[0].shape[i];
        n *= (size_t)in[0].shape[i];
    }
    if (n > G_N_ELEMENTS(g_last_in))
        n = G_N_ELEMENTS(g_last_in);
    memcpy(g_last_in, in[0].ptr, n * sizeof(float));
}

static void one_out(MockOut *o, const char *name, const void *data, int64_t n)
{
    o->name = name;
    o->data = data;
    o->shape_len = 2;
    o->shape[0] = 1;
    o->shape[1] = n;
    o->device = g_device_out;
}

static int engine_graph(const char *model, const ProviderTensor *in, int32_t n_in, MockOut *outs,
                        int32_t *n_out)
{
    static float sum[3 * 8 * 8];
    if (g_run_fails)
        return -1;
    if (strcmp(model, "tiny_add.onnx") == 0) {
        /* Add(A, B) -> C, both [1,3,8,8]. */
        if (n_in != 2 || strcmp(in[0].name, "A") != 0 || strcmp(in[1].name, "B") != 0)
            return -1;
        note_input(in, n_in);
        for (size_t i = 0; i < G_N_ELEMENTS(sum); i++)
            sum[i] = ((const float *)in[0].ptr)[i] + ((const float *)in[1].ptr)[i];
        outs[0].name = "C";
        outs[0].data = sum;
        outs[0].shape_len = 4;
        memcpy(outs[0].shape, in[0].shape, 4 * sizeof(int64_t));
        outs[0].device = g_device_out;
        *n_out = 1;
        return 0;
    }
    if (n_in != 1)
        return -1;
    if (strcmp(model, "named.onnx") == 0 && strcmp(in[0].name, "image_input") == 0) {
        note_input(in, n_in);
        one_out(&outs[0], "probs", g_probs, 4);
        *n_out = 1;
        return 0;
    }
    if (strcmp(model, "det.onnx") == 0 && strcmp(in[0].name, "input") == 0) {
        note_input(in, n_in);
        one_out(&outs[0], "det", g_det, 6);
        *n_out = 1;
        return 0;
    }
    return -1;
}

/* ---- Meta pools (linked with --wrap) --------------------------------------
 * includes/nvdsmeta.h does not promise the acquire calls never return NULL. */
static int g_no_obj_meta, g_no_classifier_meta, g_no_label_meta;
NvDsObjectMeta *__real_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *b);
NvDsObjectMeta *__wrap_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *b);
NvDsObjectMeta *__wrap_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *b)
{
    return g_no_obj_meta ? NULL : __real_nvds_acquire_obj_meta_from_pool(b);
}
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

static int g_no_user_meta;
NvDsUserMeta *__real_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *b);
NvDsUserMeta *__wrap_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *b);
NvDsUserMeta *__wrap_nvds_acquire_user_meta_from_pool(NvDsBatchMeta *b)
{
    return g_no_user_meta ? NULL : __real_nvds_acquire_user_meta_from_pool(b);
}

static guint pools_in_use(const NvDsBatchMeta *b)
{
    return b->obj_meta_pool->num_full_elements + b->classifier_meta_pool->num_full_elements +
           b->label_info_meta_pool->num_full_elements;
}

/* ---- Helpers ------------------------------------------------------------ */

static char *write_file(const char *name, const char *text)
{
    char *path = g_build_filename(g_dir, name, NULL);
    CHECK(g_file_set_contents(path, text, -1, NULL), name);
    return path;
}

static NvInferServerEngine *open_yaml(const char *name, const char *yaml)
{
    NvInferServerCfg cfg;
    char *path = write_file(name, yaml);
    NvInferServerEngine *e;
    nvinferserver_cfg_init(&cfg);
    CHECK(nvinferserver_cfg_parse(&cfg, path, NULL), name);
    e = nvinferserver_engine_open(&cfg);
    g_free(path);
    return e;
}

typedef struct {
    GstBuffer *buf;
    GstVideoInfo info;
    GstVideoFrame vf;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
} Frame;

/* A uniform frame. RGBA takes r,g,b; NV12 takes y,u,v. */
static void frame_init(Frame *f, GstVideoFormat fmt, int w, int h, guint8 a, guint8 b, guint8 c)
{
    gst_video_info_init(&f->info);
    gst_video_info_set_format(&f->info, fmt, (guint)w, (guint)h);
    f->buf = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(&f->info), NULL);
    gst_video_frame_map(&f->vf, &f->info, f->buf, GST_MAP_READWRITE);
    if (fmt == GST_VIDEO_FORMAT_NV12) {
        guint8 *yp = GST_VIDEO_FRAME_PLANE_DATA(&f->vf, 0);
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(&f->vf, 1);
        int ys = GST_VIDEO_FRAME_PLANE_STRIDE(&f->vf, 0);
        int uvs = GST_VIDEO_FRAME_PLANE_STRIDE(&f->vf, 1);
        for (int y = 0; y < h; y++)
            memset(yp + y * ys, a, (size_t)w);
        for (int y = 0; y < h / 2; y++) {
            for (int x = 0; x < w; x += 2) {
                uv[y * uvs + x] = b;
                uv[y * uvs + x + 1] = c;
            }
        }
    }
    else {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f->vf, 0);
        int s = GST_VIDEO_FRAME_PLANE_STRIDE(&f->vf, 0);
        for (int y = 0; y < h; y++) {
            for (int x = 0; x < w; x++) {
                guint8 *px = p + y * s + x * 4;
                px[0] = a;
                px[1] = b;
                px[2] = c;
                px[3] = 255;
            }
        }
    }
    f->batch = nvds_create_batch_meta(1);
    f->fm = nvds_acquire_frame_meta_from_pool(f->batch);
    f->fm->source_frame_width = w;
    f->fm->source_frame_height = h;
    nvds_add_frame_meta_to_batch(f->batch, f->fm);
}

static void frame_clear(Frame *f)
{
    nvds_destroy_batch_meta(f->batch);
    gst_video_frame_unmap(&f->vf);
    gst_buffer_unref(f->buf);
}

static NvDsInferTensorMeta *tensor_meta(NvDsFrameMeta *fm, int *count)
{
    NvDsInferTensorMeta *first = NULL;
    *count = 0;
    for (GList *u = fm->frame_user_meta_list; u; u = u->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)u->data;
        if (um->base_meta.meta_type == NVDSINFER_TENSOR_OUTPUT_META) {
            if (!first)
                first = (NvDsInferTensorMeta *)um->user_meta_data;
            (*count)++;
        }
    }
    return first;
}

static int fnear(float a, float b)
{
    return fabsf(a - b) < 1e-3f;
}

/* ---- Engine ------------------------------------------------------------- */

static void test_open_close(void)
{
    NvInferServerCfg cfg;
    NvInferServerEngine *e;
    Frame f;
    CHECK(nvinferserver_engine_open(NULL) == NULL, "NULL cfg does not open");
    nvinferserver_cfg_init(&cfg);
    CHECK(nvinferserver_engine_open(&cfg) == NULL, "no model does not open");
    g_strlcpy(cfg.onnx_file, "/no/such/model.onnx", sizeof cfg.onnx_file);
    CHECK(nvinferserver_engine_open(&cfg) == NULL, "absent model does not open");
    CHECK(!nvinferserver_engine_ready(NULL), "NULL engine is not ready");
    CHECK(strcmp(nvinferserver_engine_backend(NULL), "dummy") == 0, "no engine is the dummy");
    CHECK(nvinferserver_engine_ort_ep_selected(NULL) == 0, "no engine has no ORT EP");
    nvinferserver_engine_close(NULL);

    g_strlcpy(cfg.onnx_file, TINY_ADD, sizeof cfg.onnx_file);
    e = nvinferserver_engine_open(&cfg);
    CHECK(e && nvinferserver_engine_ready(e), "tiny_add opens on native MIGraphX");
    CHECK(e && strcmp(nvinferserver_engine_backend(e), "migraphx") == 0, "backend migraphx");
    CHECK(nvinferserver_engine_ort_ep_selected(e) == 0, "native engine has no ORT EP");
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 1, 2, 3);
    CHECK(!nvinferserver_engine_infer_frame(NULL, &f.vf, f.fm, f.batch), "NULL engine");
    CHECK(!nvinferserver_engine_infer_frame(e, NULL, f.fm, f.batch), "NULL frame");
    CHECK(!nvinferserver_engine_infer_frame(e, &f.vf, NULL, f.batch), "NULL frame meta");
    CHECK(!nvinferserver_engine_infer_frame(e, &f.vf, f.fm, NULL), "NULL batch");
    frame_clear(&f);
    nvinferserver_engine_close(e);
}

static void test_tensor_meta_and_preprocess(void)
{
    char yaml[1024];
    NvInferServerEngine *e;
    NvDsInferTensorMeta *tm;
    Frame f;
    int n;
    snprintf(yaml, sizeof yaml,
             "infer_config:\n"
             "  unique_id: 3\n"
             "  gpu_ids: [0]\n"
             "  onnx: %s\n"
             "  backend:\n"
             "    inputs:\n"
             "      - name: A\n"
             "        dims: [3, 8, 8]\n"
             "  preprocess:\n"
             "    normalize:\n"
             "      scale_factor: 0.5\n"
             "output_control:\n"
             "  output_tensor_meta: true\n",
             TINY_ADD);
    e = open_yaml("add.yaml", yaml);
    CHECK(e != NULL, "tiny_add config opens");
    if (!e)
        return;

    /* RGBA (200, 100, 50) scaled by 0.5; C = A + B = 2A. */
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 16, 16, 200, 100, 50);
    CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "infer RGBA");
    CHECK(g_last_n_in == 2 && strcmp(g_last_name, "A") == 0, "Add binds A and B");
    CHECK(g_last_shape[1] == 3 && g_last_shape[2] == 8 && g_last_shape[3] == 8, "NCHW 3x8x8");
    CHECK(fnear(g_last_in[0], 100.f) && fnear(g_last_in[64], 50.f) && fnear(g_last_in[128], 25.f),
          "planar R, G, B times scale_factor");
    tm = tensor_meta(f.fm, &n);
    CHECK(n == 1 && tm, "one NvDsInferTensorMeta");
    if (tm) {
        NvDsInferLayerInfo *li = &tm->output_layers_info[0];
        CHECK(tm->unique_id == 3, "tensor meta unique_id");
        CHECK(tm->num_output_layers == 1, "one output layer");
        CHECK(tm->network_info.channels == 3 && tm->network_info.height == 8 &&
                  tm->network_info.width == 8,
              "network_info from input dims");
        CHECK(strcmp(li->layerName, "C") == 0, "output layer name");
        CHECK(li->inferDims.numElements == 192 && li->inferDims.numDims == 4, "output dims");
        CHECK(li->dataType == FLOAT, "float output");
        CHECK(fnear(((float *)tm->out_buf_ptrs_host[0])[0], 200.f), "host buffer holds C");
        CHECK(li->buffer == tm->out_buf_ptrs_host[0], "layer buffer is the host buffer");
    }
    /* DS meta copy duplicates the tensor meta; the batch release frees both. */
    {
        NvDsBatchMeta *dst = nvds_create_batch_meta(1);
        NvDsFrameMeta *dfm = nvds_acquire_frame_meta_from_pool(dst);
        NvDsInferTensorMeta *copy;
        nvds_add_frame_meta_to_batch(dst, dfm);
        nvds_copy_frame_user_meta_list(f.fm->frame_user_meta_list, dfm);
        copy = tensor_meta(dfm, &n);
        CHECK(n == 1 && copy && copy != tm, "copied tensor meta is a new object");
        if (copy && tm) {
            CHECK(copy->out_buf_ptrs_host[0] != tm->out_buf_ptrs_host[0], "deep buffer copy");
            CHECK(fnear(((float *)copy->out_buf_ptrs_host[0])[191],
                        ((float *)tm->out_buf_ptrs_host[0])[191]),
                  "copied values");
            CHECK(strcmp(copy->output_layers_info[0].layerName, "C") == 0, "copied layer name");
        }
        nvds_destroy_batch_meta(dst);
    }
    /* The release and copy functions are public NvDsUserMeta fields: a user
     * meta without (or already stripped of) its tensor meta is a no-op. */
    {
        NvDsUserMeta *um = NULL;
        for (GList *u = f.fm->frame_user_meta_list; u; u = u->next)
            if (((NvDsUserMeta *)u->data)->base_meta.meta_type == NVDSINFER_TENSOR_OUTPUT_META)
                um = u->data;
        CHECK(um && um->base_meta.release_func && um->base_meta.copy_func, "tensor meta funcs");
        if (um) {
            NvDsUserMeta empty;
            memset(&empty, 0, sizeof empty);
            um->base_meta.release_func(NULL, NULL);
            um->base_meta.release_func(&empty, NULL);
            CHECK(empty.user_meta_data == NULL, "release of an empty user meta");
            CHECK(um->base_meta.copy_func(NULL, NULL) == NULL, "copy of no user meta");
            CHECK(um->base_meta.copy_func(&empty, NULL) == NULL, "copy of an empty user meta");
            /* A layer without a host buffer copies as a layer without one. */
            {
                NvDsInferTensorMeta *t = um->user_meta_data, *c;
                void *host = t->out_buf_ptrs_host[0];
                t->out_buf_ptrs_host[0] = NULL;
                c = um->base_meta.copy_func(um, NULL);
                t->out_buf_ptrs_host[0] = host;
                CHECK(c && c->out_buf_ptrs_host[0] == NULL &&
                          c->output_layers_info[0].buffer == NULL,
                      "copy of a layer without a host buffer");
                if (c) {
                    NvDsUserMeta holder;
                    memset(&holder, 0, sizeof holder);
                    holder.user_meta_data = c;
                    um->base_meta.release_func(&holder, NULL);
                }
            }
        }
    }
    frame_clear(&f);

    /* An empty user meta pool: no tensor meta, and the next frame gets one. */
    g_no_user_meta = 1;
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 1, 1, 1);
    CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "empty user meta pool");
    tensor_meta(f.fm, &n);
    CHECK(n == 0, "empty user meta pool attaches no tensor meta");
    frame_clear(&f);
    g_no_user_meta = 0;
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 1, 1, 1);
    CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "next tensor frame");
    tensor_meta(f.fm, &n);
    CHECK(n == 1, "the next frame gets its tensor meta");
    frame_clear(&f);

    /* A format the element does not negotiate reads as black, like RGBA 0,0,0. */
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 0, 0, 0);
    CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "infer black RGBA");
    frame_clear(&f);
    {
        float black[3 * 8 * 8];
        memcpy(black, g_last_in, sizeof black);
        gst_video_info_init(&f.info);
        gst_video_info_set_format(&f.info, GST_VIDEO_FORMAT_GRAY8, 8, 8);
        f.buf = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(&f.info), NULL);
        gst_buffer_memset(f.buf, 0, 0xff, GST_VIDEO_INFO_SIZE(&f.info));
        gst_video_frame_map(&f.vf, &f.info, f.buf, GST_MAP_READ);
        f.batch = nvds_create_batch_meta(1);
        f.fm = nvds_acquire_frame_meta_from_pool(f.batch);
        nvds_add_frame_meta_to_batch(f.batch, f.fm);
        CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "infer GRAY8");
        CHECK(memcmp(black, g_last_in, sizeof black) == 0, "GRAY8 is sampled as black");
        frame_clear(&f);
    }

    /* NV12 BT.601: Y 81, U 90, V 240 is pure red. */
    frame_init(&f, GST_VIDEO_FORMAT_NV12, 8, 8, 81, 90, 240);
    CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "infer NV12");
    CHECK(g_last_in[0] > 125.f && g_last_in[64] < 3.f && g_last_in[128] < 3.f, "NV12 red");
    frame_clear(&f);

    /* A failed run attaches nothing and fails the frame: DeepStream's
     * gst-nvinferserver posts "inference failed" and stops the stream
     * (src/gst-plugins/gst-nvinferserver/gstnvinferserver.cpp:581-585). */
    g_run_fails = 1;
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 1, 1, 1);
    CHECK(!nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "failed run fails");
    tensor_meta(f.fm, &n);
    CHECK(n == 0, "failed run attaches no tensor meta");
    frame_clear(&f);
    g_run_fails = 0;

    /* An output left in device memory without a HIP device attaches nothing. */
    if (access("/dev/kfd", F_OK) != 0) {
        g_device_out = 1;
        frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 1, 1, 1);
        CHECK(!nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "device output");
        tensor_meta(f.fm, &n);
        CHECK(n == 0, "uncopyable device output attaches nothing");
        frame_clear(&f);
        g_device_out = 0;
    }
    nvinferserver_engine_close(e);
}

static void test_classifier(void)
{
    char yaml[1024];
    char *labels = write_file("labels.txt", "cat\r\ndog\r\n bird \r\nfish\r\n");
    char *short_labels = write_file("short.txt", "cat\n");
    char *model = write_file("named.onnx", "named");
    NvInferServerEngine *e;
    Frame f;
    NvDsObjectMeta *obj;
    int n;

    snprintf(yaml, sizeof yaml,
             "infer_config:\n"
             "  unique_id: 4\n"
             "  onnx: %s\n"
             "  backend:\n"
             "    inputs:\n"
             "      - dims: [1, 8, 8]\n"
             "  preprocess:\n"
             "    tensor_name: image_input\n"
             "  postprocess:\n"
             "    labelfile_path: %s\n"
             "    classification:\n",
             model, labels);
    e = open_yaml("cls.yaml", yaml);
    CHECK(e != NULL, "classifier opens");
    if (!e)
        goto out;
    g_probs[0] = 0.1f;
    g_probs[1] = 0.2f;
    g_probs[2] = 0.6f;
    g_probs[3] = 0.1f;
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 6, 30, 60, 90);
    CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "infer classifier");
    CHECK(strcmp(g_last_name, "image_input") == 0, "preprocess.tensor_name is the input");
    CHECK(g_last_shape[1] == 1 && fnear(g_last_in[0], 60.f), "one channel is the RGB mean");
    tensor_meta(f.fm, &n);
    CHECK(n == 0, "no tensor meta unless output_tensor_meta");
    obj = f.fm->obj_meta_list ? (NvDsObjectMeta *)f.fm->obj_meta_list->data : NULL;
    CHECK(obj != NULL, "classifier attaches an object");
    if (obj) {
        NvDsClassifierMeta *cm = obj->classifier_meta_list
                                     ? (NvDsClassifierMeta *)obj->classifier_meta_list->data
                                     : NULL;
        NvDsLabelInfo *li =
            cm && cm->label_info_list ? (NvDsLabelInfo *)cm->label_info_list->data : NULL;
        CHECK(strcmp(obj->obj_label, "bird") == 0, "argmax labelfile line, trimmed");
        CHECK(obj->class_id == 2 && fnear(obj->confidence, 0.6f), "class and confidence");
        CHECK(obj->unique_component_id == 4, "classifier unique id");
        CHECK(fnear(obj->rect_params.width, 8.f) && fnear(obj->rect_params.height, 6.f),
              "full-frame object");
        CHECK(cm && cm->unique_component_id == 4, "classifier meta unique id");
        CHECK(li && strcmp(li->result_label, "bird") == 0 && li->result_class_id == 2 &&
                  li->num_classes == 4 && fnear(li->result_prob, 0.6f),
              "label info");
    }
    frame_clear(&f);

    /* The labels file is read once; a second frame uses the same labels. */
    g_probs[2] = 0.f;
    g_probs[3] = 0.9f;
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 0, 0, 0);
    CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "second classifier frame");
    obj = f.fm->obj_meta_list ? (NvDsObjectMeta *)f.fm->obj_meta_list->data : NULL;
    CHECK(obj && strcmp(obj->obj_label, "fish") == 0, "second frame label");
    frame_clear(&f);

    /* An empty meta pool: nothing is attached, every meta already acquired
     * goes back to its pool, and the next frame is classified again. */
    {
        int *which[] = {&g_no_obj_meta, &g_no_classifier_meta, &g_no_label_meta};
        for (guint i = 0; i < G_N_ELEMENTS(which); i++) {
            guint before;
            frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 0, 0, 0);
            before = pools_in_use(f.batch);
            *which[i] = 1;
            CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch),
                  "classifier with an empty meta pool");
            *which[i] = 0;
            CHECK(f.fm->obj_meta_list == NULL, "empty meta pool attaches nothing");
            CHECK(pools_in_use(f.batch) == before, "acquired metas go back to their pools");
            frame_clear(&f);
            frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 0, 0, 0);
            CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "next frame");
            obj = f.fm->obj_meta_list ? (NvDsObjectMeta *)f.fm->obj_meta_list->data : NULL;
            CHECK(obj && strcmp(obj->obj_label, "fish") == 0 && obj->classifier_meta_list,
                  "the next frame is classified");
            frame_clear(&f);
        }
    }

    /* A single-input graph is re-bound by its name after the first run. */
    g_run_fails = 1;
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 0, 0, 0);
    CHECK(!nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "classifier run fails");
    CHECK(f.fm->obj_meta_list == NULL, "failed classifier run attaches nothing");
    frame_clear(&f);
    g_run_fails = 0;
    nvinferserver_engine_close(e);

    /* An argmax past the end of the labels file attaches nothing. */
    snprintf(yaml, sizeof yaml,
             "infer_config:\n"
             "  onnx: %s\n"
             "  preprocess:\n"
             "    tensor_name: image_input\n"
             "postprocess:\n"
             "  labelfile_path: %s\n"
             "  classification {\n",
             model, short_labels);
    e = open_yaml("cls_short.yaml", yaml);
    CHECK(e != NULL, "short-label classifier opens");
    if (e) {
        frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 0, 0, 0);
        CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "short labels");
        CHECK(f.fm->obj_meta_list == NULL, "argmax without a label attaches nothing");
        frame_clear(&f);
        nvinferserver_engine_close(e);
    }

    /* A missing labels file attaches nothing. */
    snprintf(yaml, sizeof yaml,
             "infer_config:\n"
             "  onnx: %s\n"
             "  preprocess:\n"
             "    tensor_name: image_input\n"
             "postprocess:\n"
             "  labelfile_path: /no/such/labels.txt\n"
             "  classification:\n",
             model);
    e = open_yaml("cls_nolabels.yaml", yaml);
    if (e) {
        frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 0, 0, 0);
        CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "no labels file");
        CHECK(f.fm->obj_meta_list == NULL, "missing labels file attaches nothing");
        frame_clear(&f);
        nvinferserver_engine_close(e);
    }
    else {
        CHECK(0, "no-labels classifier opens");
    }
out:
    g_free(labels);
    g_free(short_labels);
    g_free(model);
}

static void test_detector(void)
{
    char yaml[1024];
    char *model = write_file("det.onnx", "det");
    NvInferServerEngine *e;
    Frame f;
    NvDsObjectMeta *obj;

    snprintf(yaml, sizeof yaml,
             "infer_config:\n"
             "  unique_id: 6\n"
             "  onnx: %s\n"
             "  postprocess:\n"
             "    detection {\n",
             model);
    e = open_yaml("det.yaml", yaml);
    CHECK(e != NULL, "detector opens");
    if (!e) {
        g_free(model);
        return;
    }
    /* left 10, top 20, width 30, height 40, score 0.8, class 2 */
    g_det[0] = 10.f;
    g_det[1] = 20.f;
    g_det[2] = 30.f;
    g_det[3] = 40.f;
    g_det[4] = 0.8f;
    g_det[5] = 2.f;
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 0, 0, 0);
    CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "infer detector");
    CHECK(strcmp(g_last_name, "input") == 0, "an unnamed single input still binds");
    obj = f.fm->obj_meta_list ? (NvDsObjectMeta *)f.fm->obj_meta_list->data : NULL;
    CHECK(obj != NULL, "detector attaches an object");
    if (obj) {
        CHECK(fnear(obj->rect_params.left, 10.f) && fnear(obj->rect_params.top, 20.f) &&
                  fnear(obj->rect_params.width, 30.f) && fnear(obj->rect_params.height, 40.f),
              "detector rect");
        CHECK(obj->class_id == 2 && fnear(obj->confidence, 0.8f), "detector class and score");
        CHECK(obj->unique_component_id == 6, "detector unique id");
    }
    frame_clear(&f);

    /* An empty object pool: no box, and the next frame still gets one. */
    g_no_obj_meta = 1;
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 0, 0, 0);
    CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "detector, empty pool");
    CHECK(f.fm->obj_meta_list == NULL, "empty object pool attaches no box");
    frame_clear(&f);
    g_no_obj_meta = 0;
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 0, 0, 0);
    CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch) && f.fm->obj_meta_list,
          "the next detector frame gets its box");
    frame_clear(&f);

    /* A zero score is no detection. */
    g_det[4] = 0.8f;
    {
        char other[512];
        NvInferServerEngine *o;
        snprintf(other, sizeof other, "infer_config:\n  unique_id: 7\n  onnx: %s\n", model);
        o = open_yaml("det-other.yaml", other);
        CHECK(o != NULL, "six-output model without detection opens");
        frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 0, 0, 0);
        CHECK(o && nvinferserver_engine_infer_frame(o, &f.vf, f.fm, f.batch), "infer other");
        CHECK(f.fm->obj_meta_list == NULL, "six floats are a box only for a detector");
        frame_clear(&f);
        nvinferserver_engine_close(o);
    }
    g_det[4] = 0.f;
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 0, 0, 0);
    CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "zero score");
    CHECK(f.fm->obj_meta_list == NULL, "zero score attaches nothing");
    frame_clear(&f);
    nvinferserver_engine_close(e);
    g_free(model);
}

/* HIP_LIB names the HIP runtime used to copy device outputs. A library without
 * hipMemcpy leaves a device output uncopyable: nothing is attached, the buffer
 * still flows. Runs in its own process (the runtime is resolved once). */
static void test_no_hip_runtime(void)
{
    char yaml[512];
    NvInferServerEngine *e;
    Frame f;
    int n;
    setenv("HIP_LIB", "libm.so.6", 1);
    snprintf(yaml, sizeof yaml,
             "infer_config:\n  unique_id: 3\n  onnx: %s\noutput_control:\n"
             "  output_tensor_meta: true\n",
             TINY_ADD);
    e = open_yaml("nohip.yaml", yaml);
    CHECK(e != NULL, "tiny_add opens");
    if (!e)
        return;
    g_device_out = 1;
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 1, 1, 1);
    CHECK(!nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "device output, no HIP");
    tensor_meta(f.fm, &n);
    CHECK(n == 0, "a device output without hipMemcpy attaches nothing");
    frame_clear(&f);
    g_device_out = 0;
    nvinferserver_engine_close(e);
}

static int g_stub_hip_d2h;

static int stub_hip_memcpy(void *dst, const void *src, size_t n, int kind)
{
    (void)kind;
    memcpy(dst, src, n);
    return 0;
}

extern void *__real_dlopen(const char *file, int mode);
void *__wrap_dlopen(const char *file, int mode);
void *__wrap_dlopen(const char *file, int mode)
{
    if (g_stub_hip_d2h && file && strstr(file, "libamdhip64") != NULL)
        return (void *)(uintptr_t)0x1;
    return __real_dlopen(file, mode);
}

extern void *__real_dlsym(void *handle, const char *symbol);
void *__wrap_dlsym(void *handle, const char *symbol);
void *__wrap_dlsym(void *handle, const char *symbol)
{
    if (g_stub_hip_d2h && handle == (void *)(uintptr_t)0x1 && symbol &&
        strcmp(symbol, "hipMemcpy") == 0)
        return (void *)stub_hip_memcpy;
    return __real_dlsym(handle, symbol);
}

static void test_hip_d2h_ok(void)
{
    char yaml[512];
    NvInferServerEngine *e;
    Frame f;
    int n;
    unsetenv("HIP_LIB");
    g_stub_hip_d2h = 1;
    snprintf(yaml, sizeof yaml,
             "infer_config:\n  unique_id: 3\n  onnx: %s\noutput_control:\n"
             "  output_tensor_meta: true\n",
             TINY_ADD);
    e = open_yaml("d2h.yaml", yaml);
    CHECK(e != NULL, "d2h: tiny_add opens");
    if (!e) {
        g_stub_hip_d2h = 0;
        return;
    }
    g_device_out = 1;
    frame_init(&f, GST_VIDEO_FORMAT_RGBA, 8, 8, 1, 1, 1);
    CHECK(nvinferserver_engine_infer_frame(e, &f.vf, f.fm, f.batch), "device output copies d2h");
    tensor_meta(f.fm, &n);
    CHECK(n == 1, "device output attaches tensor meta after d2h copy");
    frame_clear(&f);
    g_device_out = 0;
    g_stub_hip_d2h = 0;
    nvinferserver_engine_close(e);
}

/* ---- Element ------------------------------------------------------------ */

typedef struct {
    int frames;
    int objs;
    int tensors;
} Acc;

static GstPadProbeReturn count_meta(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    Acc *acc = (Acc *)user;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(GST_PAD_PROBE_INFO_BUFFER(info));
    int n;
    (void)pad;
    for (GList *l = batch ? batch->frame_meta_list : NULL; l; l = l->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)l->data;
        acc->frames++;
        acc->objs += (int)g_list_length(fm->obj_meta_list);
        tensor_meta(fm, &n);
        acc->tensors += n;
    }
    return GST_PAD_PROBE_OK;
}

static GstElement *pipeline(const char *desc, Acc *acc)
{
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    GstElement *sink;
    GstPad *pad;
    CHECK(pipe != NULL, desc);
    if (!pipe) {
        g_clear_error(&err);
        return NULL;
    }
    memset(acc, 0, sizeof *acc);
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_meta, acc, NULL);
    gst_object_unref(pad);
    gst_object_unref(sink);
    return pipe;
}

static void play_to_eos(GstElement *pipe, const char *tag)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg;
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    msg = gst_bus_timed_pop_filtered(bus, 30 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, tag);
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
}

static void test_element(void)
{
    char yaml[1024];
    char *cfg;
    char desc[1024];
    GstElement *pipe, *inf;
    Acc acc;
    guint uid = 0;

    snprintf(yaml, sizeof yaml,
             "infer_config:\n"
             "  unique_id: 8\n"
             "  onnx: %s\n"
             "  backend:\n"
             "    inputs:\n"
             "      - name: A\n"
             "        dims: [3, 8, 8]\n"
             "output_control:\n"
             "  output_tensor_meta: true\n",
             TINY_ADD);
    cfg = write_file("element.yaml", yaml);

    /* Model inference on every frame: tensor meta, no dummy box. */
    snprintf(desc, sizeof desc,
             "videotestsrc num-buffers=3 ! video/x-raw,format=NV12,width=16,height=16 ! "
             "nvinferserver config-file-path=%s ! fakesink name=sink sync=false",
             cfg);
    pipe = pipeline(desc, &acc);
    if (pipe)
        play_to_eos(pipe, "tiny_add element EOS");
    CHECK(acc.frames == 3 && acc.tensors == 3 && acc.objs == 0, "tensor meta on every frame");

    /* interval=1 skips every other batch (dummy primary: one box per inference). */
    pipe = pipeline("videotestsrc num-buffers=4 ! video/x-raw,format=RGBA,width=16,height=16 ! "
                    "nvinferserver unique-id=1 process-mode=1 interval=1 ! fakesink name=sink "
                    "sync=false",
                    &acc);
    if (pipe)
        play_to_eos(pipe, "interval EOS");
    CHECK(acc.frames == 4 && acc.objs == 2, "interval 1 infers batches 0 and 2");

    /* A secondary after a primary reuses the batch meta and adds no box. */
    pipe = pipeline("videotestsrc num-buffers=2 ! video/x-raw,format=RGBA,width=16,height=16 ! "
                    "nvinferserver unique-id=1 ! nvinferserver unique-id=2 process-mode=2 "
                    "infer-on-gie-id=1 ! fakesink name=sink sync=false",
                    &acc);
    if (pipe)
        play_to_eos(pipe, "primary + secondary EOS");
    CHECK(acc.frames == 2 && acc.objs == 2, "secondary does not add primary boxes");

    /* config-file-path on a started element loads that model. */
    pipe = pipeline("videotestsrc num-buffers=2 ! video/x-raw,format=RGBA,width=16,height=16 ! "
                    "nvinferserver name=inf unique-id=1 ! fakesink name=sink sync=false",
                    &acc);
    if (pipe) {
        inf = gst_bin_get_by_name(GST_BIN(pipe), "inf");
        gst_element_set_state(pipe, GST_STATE_READY);
        g_object_set(inf, "config-file-path", "/no/such/config.yaml", NULL);
        g_object_get(inf, "unique-id", &uid, NULL);
        CHECK(uid == 1, "unreadable config keeps the properties");
        g_object_set(inf, "config-file-path", cfg, NULL);
        g_object_get(inf, "unique-id", &uid, NULL);
        CHECK(uid == 8, "config applied on a started element");
        gst_object_unref(inf);
        play_to_eos(pipe, "reload EOS");
    }
    CHECK(acc.tensors == 2 && acc.objs == 0, "reloaded model infers instead of the dummy");

    /* A config whose model cannot open on a started element: dummy boxes. */
    snprintf(yaml, sizeof yaml, "infer_config:\n  unique_id: 9\n  onnx: /no/such/model.onnx\n");
    g_free(cfg);
    cfg = write_file("missing.yaml", yaml);
    pipe = pipeline("videotestsrc num-buffers=2 ! video/x-raw,format=RGBA,width=16,height=16 ! "
                    "nvinferserver name=inf process-mode=1 ! fakesink name=sink sync=false",
                    &acc);
    if (pipe) {
        inf = gst_bin_get_by_name(GST_BIN(pipe), "inf");
        gst_element_set_state(pipe, GST_STATE_READY);
        g_object_set(inf, "config-file-path", cfg, NULL);
        gst_object_unref(inf);
        play_to_eos(pipe, "missing model EOS");
    }
    CHECK(acc.objs == 2 && acc.tensors == 0, "unopenable model falls back to the dummy box");
    g_free(cfg);

    /* A model run that fails is an element error, as in DeepStream
     * (gstnvinferserver.cpp:581-585: LIBRARY FAILED, "inference failed with
     * unique-id:%d"): the pipeline stops with that error instead of running
     * on without metadata, and it does not hang. */
    snprintf(yaml, sizeof yaml,
             "infer_config:\n  unique_id: 8\n  onnx: %s\noutput_control:\n"
             "  output_tensor_meta: true\n",
             TINY_ADD);
    cfg = write_file("runfail.yaml", yaml);
    snprintf(desc, sizeof desc,
             "videotestsrc num-buffers=3 ! video/x-raw,format=RGBA,width=8,height=8 ! "
             "nvinferserver config-file-path=%s ! fakesink name=sink sync=false",
             cfg);
    pipe = pipeline(desc, &acc);
    if (pipe) {
        GstBus *bus = gst_element_get_bus(pipe);
        GstMessage *msg;
        g_run_fails = 1;
        gst_element_set_state(pipe, GST_STATE_PLAYING);
        msg = gst_bus_timed_pop_filtered(bus, 30 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR, "failed run posts an error");
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *err = NULL;
            gst_message_parse_error(msg, &err, NULL);
            CHECK(err && g_error_matches(err, GST_LIBRARY_ERROR, GST_LIBRARY_ERROR_FAILED),
                  "LIBRARY FAILED");
            CHECK(err && strstr(err->message, "inference failed with unique-id:8"),
                  "error names the failed inference");
            g_clear_error(&err);
        }
        if (msg)
            gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        g_run_fails = 0;
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }
    CHECK(acc.tensors == 0, "failed run attaches no tensor meta");
    g_free(cfg);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    unsetenv("MAINSTREAM_MXR_CACHE");
    unsetenv("MAINSTREAM_INFER_PROVIDER");
    if (!mkdtemp(g_dir)) {
        perror("mkdtemp");
        return 1;
    }
    mock_mgx_install(engine_graph);
    CHECK(gst_nvinferserver_register(NULL), "register");
    if (argc > 1 && strcmp(argv[1], "nohip") == 0) {
        test_no_hip_runtime();
        if (g_fail)
            return 1;
        printf("nvinferserver_engine nohip: all checks passed\n");
        return 0;
    }
    if (argc > 1 && strcmp(argv[1], "d2h") == 0) {
        test_hip_d2h_ok();
        if (g_fail)
            return 1;
        printf("nvinferserver_engine d2h: all checks passed\n");
        return 0;
    }
    test_open_close();
    test_tensor_meta_and_preprocess();
    test_classifier();
    test_detector();
    test_element();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinferserver_engine: all checks passed\n");
    return 0;
}
