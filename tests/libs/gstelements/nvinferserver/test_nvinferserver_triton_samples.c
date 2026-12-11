/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinferserver scheduling of the two unmodified Triton samples
 * (patches/MANIFEST.md triton-ensemble.patch and triton-onnx-yolo.patch).
 *
 * Contract inputs:
 *   - src/apps/sample_apps/TritonBackendEnsemble: config_infer_primary.txt
 *     (Primary_Detector reads output_cov/Sigmoid:0 + output_bbox/BiasAdd:0,
 *     4 classes, pre_threshold 0.4, nms iou 0.5 topk 20) and
 *     config_infer_secondary_ensemble.txt (triton_custom_backend_ensemble,
 *     operate_on_gie_id 1, operate_on_class_ids [0], bbox_filter 128x128),
 *     the triton_model_repo layout, the custom processor (VEHICLE_MAKE /
 *     VEHICLE_TYPE labels above 0.51) and the recommended.cc backend.
 *   - src/apps/sample_apps/TritonOnnxYolo: the yolov3-10_onnx config, the
 *     model repository layout <repo>/<model>/1/<file>, custom_lib, and the
 *     processor (image_shape = [height, width]; boxes are top, left, bottom,
 *     right; indices are [batch, class, box]).
 *   - Graph values follow tests/fixtures/triton_ensemble and triton_yolo
 *     generator docstrings.
 *
 * The MIGraphX C API is the mock in mock_mgx.c. Everything above it (the
 * provider, nvinferserver, the sample processors and backend) is shipped code.
 */
#include <gst/gst.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "gstnvinferserver.h"
#include "mock_mgx.h"
#include "nvbufsurface.h"
#include "nvdsmeta.h"
#include "nvinferserver_cfg.h"
#include "nvinferserver_ensemble.h"
#include "nvinferserver_yolo.h"

#ifndef NVINFERSERVER_REPO_ROOT
#define NVINFERSERVER_REPO_ROOT "."
#endif

static int g_fail;

/* includes/nvdsmeta.h does not promise an object meta (-Wl,--wrap). */
static int g_no_obj_meta;
NvDsObjectMeta *__real_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *b);
NvDsObjectMeta *__wrap_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *b);
NvDsObjectMeta *__wrap_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *b)
{
    return g_no_obj_meta ? NULL : __real_nvds_acquire_obj_meta_from_pool(b);
}
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define ENSEMBLE_DIR NVINFERSERVER_REPO_ROOT "/src/apps/sample_apps/TritonBackendEnsemble"
#define YOLO_DIR NVINFERSERVER_REPO_ROOT "/src/apps/sample_apps/TritonOnnxYolo"
#define FIXTURES NVINFERSERVER_REPO_ROOT "/tests/fixtures"

static int near(float a, float b)
{
    return fabsf(a - b) < 0.01f;
}

/* ---- Graphs behind the MIGraphX boundary -------------------------------- */

enum {
    G_OK = 0,
    G_RUN_FAILS,     /* program_run error */
    G_NO_OUTPUT,     /* required output tensor absent */
    G_DEVICE_OUTPUT, /* output left in device memory */
    G_GRID_MISMATCH, /* coverage and bbox grids differ */
    G_NMS,           /* overlapping boxes, two classes */
    G_MANY,          /* 25 disjoint detections */
};

static int g_mode;
static float g_image_shape[2];
static int g_image_shape_seen;

static int has_input(const ProviderTensor *in, int32_t n_in, const char *name, int64_t c, int64_t h,
                     int64_t w)
{
    for (int32_t i = 0; i < n_in; i++) {
        if (!in[i].name || strcmp(in[i].name, name) != 0)
            continue;
        if (in[i].shape_len == 4 && in[i].shape[1] == c && in[i].shape[2] == h &&
            in[i].shape[3] == w)
            return 1;
        if (in[i].shape_len == 2 && in[i].shape[1] == c)
            return 1;
    }
    return 0;
}

static void set_out(MockOut *o, const char *name, const void *data, int32_t nd, int64_t d0,
                    int64_t d1, int64_t d2, int64_t d3)
{
    o->name = name;
    o->data = data;
    o->shape_len = nd;
    o->shape[0] = d0;
    o->shape[1] = d1;
    o->shape[2] = d2;
    o->shape[3] = d3;
    o->device = g_mode == G_DEVICE_OUTPUT;
}

static int primary_graph(const ProviderTensor *in, int32_t n_in, MockOut *outs, int32_t *n_out)
{
    /* Class 0 coverage 0.90, box cx,cy,w,h = 0.5 of the frame. */
    static float cov[4] = {0.90f, 0.01f, 0.01f, 0.01f};
    static float bbox[16] = {0.5f, 0.5f, 0.5f, 0.5f};
    /* 2x2 grid: cells (0,0) 0.9 and (0,1) 0.8 carry the same class-0 box;
     * class 1 at (0,0) carries it too. Cell (1,0) class 0 is above 1.
     * Cell (1,1) class 0 is a 1-pixel-wide box. */
    static float cov_nms[4 * 4];
    static float bbox_nms[16 * 4];
    /* 5x5 grid of disjoint class-0 boxes, all 0.9. */
    static float cov_many[4 * 25];
    static float bbox_many[16 * 25];
    if (!has_input(in, n_in, "input_1:0", 3, 32, 32) || g_mode == G_RUN_FAILS)
        return -1;
    if (g_mode == G_NO_OUTPUT) {
        set_out(&outs[0], "output_cov/Sigmoid:0", cov, 4, 1, 4, 1, 1);
        *n_out = 1;
        return 0;
    }
    if (g_mode == G_GRID_MISMATCH) {
        set_out(&outs[0], "output_cov/Sigmoid:0", cov, 4, 1, 4, 1, 1);
        set_out(&outs[1], "output_bbox/BiasAdd:0", bbox_nms, 4, 1, 16, 2, 2);
        *n_out = 2;
        return 0;
    }
    if (g_mode == G_NMS) {
        /* index = (channel * 2 + y) * 2 + x */
        memset(cov_nms, 0, sizeof cov_nms);
        memset(bbox_nms, 0, sizeof bbox_nms);
        cov_nms[(0 * 2 + 0) * 2 + 0] = 0.9f;
        cov_nms[(0 * 2 + 0) * 2 + 1] = 0.8f;
        cov_nms[(1 * 2 + 0) * 2 + 0] = 0.7f;
        cov_nms[(0 * 2 + 1) * 2 + 0] = 1.5f;
        cov_nms[(0 * 2 + 1) * 2 + 1] = 0.9f;
        for (int x = 0; x < 2; x++) {
            for (int k = 0; k < 4; k++) {
                bbox_nms[((0 * 4 + k) * 2 + 0) * 2 + x] = 0.5f;
                bbox_nms[((1 * 4 + k) * 2 + 0) * 2 + x] = 0.5f;
                bbox_nms[((0 * 4 + k) * 2 + 1) * 2 + 0] = 0.5f;
            }
        }
        /* (1,1): cx 0.5, cy 0.5, w 0.0001 of the frame, h 0.5 */
        bbox_nms[((0 * 4 + 0) * 2 + 1) * 2 + 1] = 0.5f;
        bbox_nms[((0 * 4 + 1) * 2 + 1) * 2 + 1] = 0.5f;
        bbox_nms[((0 * 4 + 2) * 2 + 1) * 2 + 1] = 0.0001f;
        bbox_nms[((0 * 4 + 3) * 2 + 1) * 2 + 1] = 0.5f;
        set_out(&outs[0], "output_cov/Sigmoid:0", cov_nms, 4, 1, 4, 2, 2);
        set_out(&outs[1], "output_bbox/BiasAdd:0", bbox_nms, 4, 1, 16, 2, 2);
        *n_out = 2;
        return 0;
    }
    if (g_mode == G_MANY) {
        memset(cov_many, 0, sizeof cov_many);
        memset(bbox_many, 0, sizeof bbox_many);
        for (int y = 0; y < 5; y++) {
            for (int x = 0; x < 5; x++) {
                int cell = y * 5 + x;
                cov_many[cell] = 0.9f;
                bbox_many[(0 * 25) + cell] = (x + 0.5f) / 5.f;
                bbox_many[(1 * 25) + cell] = (y + 0.5f) / 5.f;
                bbox_many[(2 * 25) + cell] = 0.1f;
                bbox_many[(3 * 25) + cell] = 0.1f;
            }
        }
        set_out(&outs[0], "output_cov/Sigmoid:0", cov_many, 4, 1, 4, 5, 5);
        set_out(&outs[1], "output_bbox/BiasAdd:0", bbox_many, 4, 1, 16, 5, 5);
        *n_out = 2;
        return 0;
    }
    set_out(&outs[0], "output_cov/Sigmoid:0", cov, 4, 1, 4, 1, 1);
    set_out(&outs[1], "output_bbox/BiasAdd:0", bbox, 4, 1, 16, 1, 1);
    *n_out = 2;
    return 0;
}

static int classifier_graph(int classes, int peak, const ProviderTensor *in, int32_t n_in,
                            MockOut *outs, int32_t *n_out)
{
    static float make[20];
    static float type[6];
    float *p = classes == 20 ? make : type;
    if (!has_input(in, n_in, "input_1:0", 3, 224, 224) || g_mode == G_RUN_FAILS)
        return -1;
    for (int i = 0; i < classes; i++)
        p[i] = i == peak ? 0.80f : 0.01f;
    set_out(&outs[0], g_mode == G_NO_OUTPUT ? "logits:0" : "predictions/Softmax:0", p, 2, 1,
            g_mode == G_NO_OUTPUT ? classes - 1 : classes, 0, 0);
    *n_out = 1;
    return 0;
}

static int yolo_graph(const ProviderTensor *in, int32_t n_in, MockOut *outs, int32_t *n_out)
{
    /* Network boxes top, left, bottom, right (fixture docstring). */
    static float boxes[8] = {115, 80, 175, 160, 160, 40, 205, 100};
    static float scores[80 * 2];
    static int32_t indices[6] = {0, 0, 0, 0, 2, 1};
    if (!has_input(in, n_in, "input_1", 3, 320, 320) ||
        !has_input(in, n_in, "image_shape", 2, 0, 0) || g_mode == G_RUN_FAILS)
        return -1;
    for (int32_t i = 0; i < n_in; i++) {
        if (strcmp(in[i].name, "image_shape") == 0) {
            memcpy(g_image_shape, in[i].ptr, sizeof g_image_shape);
            g_image_shape_seen++;
        }
    }
    for (int i = 0; i < 160; i++)
        scores[i] = 0.01f;
    scores[0 * 2 + 0] = 0.90f;
    scores[2 * 2 + 1] = 0.90f;
    set_out(&outs[0], "yolonms_layer_1/ExpandDims_1:0", boxes, 3, 1, 2, 4, 0);
    set_out(&outs[1], "yolonms_layer_1/ExpandDims_3:0", scores, 3, 1, 80, 2, 0);
    set_out(&outs[2], "yolonms_layer_1/concat_2:0", indices, 2, 2, 3, 0, 0);
    *n_out = g_mode == G_NO_OUTPUT ? 2 : 3;
    return 0;
}

static int sample_graph(const char *model, const ProviderTensor *in, int32_t n_in, MockOut *outs,
                        int32_t *n_out)
{
    if (strcmp(model, "primary.onnx") == 0)
        return primary_graph(in, n_in, outs, n_out);
    if (strcmp(model, "vehicle_make.onnx") == 0)
        return classifier_graph(20, 6, in, n_in, outs, n_out); /* ford */
    if (strcmp(model, "vehicle_type.onnx") == 0)
        return classifier_graph(6, 0, in, n_in, outs, n_out); /* coupe */
    if (strcmp(model, "yolov3-10.onnx") == 0)
        return yolo_graph(in, n_in, outs, n_out);
    return -1;
}

/* ---- Meta helpers ------------------------------------------------------- */

static NvDsBatchMeta *batch_with_frames(guint n, guint w, guint h)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(n);
    for (guint i = 0; i < n; i++) {
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
        fm->source_id = i;
        fm->batch_id = i;
        fm->pipeline_width = w;
        fm->pipeline_height = h;
        fm->source_frame_width = (gint)w;
        fm->source_frame_height = (gint)h;
        nvds_add_frame_meta_to_batch(batch, fm);
    }
    return batch;
}

static NvDsFrameMeta *frame_at(NvDsBatchMeta *batch, guint idx)
{
    GList *l = g_list_nth(batch->frame_meta_list, idx);
    return l ? (NvDsFrameMeta *)l->data : NULL;
}

static guint obj_count(NvDsFrameMeta *fm)
{
    return fm ? g_list_length(fm->obj_meta_list) : 0;
}

static NvDsObjectMeta *first_obj(NvDsFrameMeta *fm)
{
    return fm && fm->obj_meta_list ? (NvDsObjectMeta *)fm->obj_meta_list->data : NULL;
}

static NvDsObjectMeta *add_obj(NvDsBatchMeta *batch, NvDsFrameMeta *fm, gint gie, gint cls,
                               float left, float top, float w, float h)
{
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->unique_component_id = gie;
    obj->class_id = cls;
    obj->rect_params.left = left;
    obj->rect_params.top = top;
    obj->rect_params.width = w;
    obj->rect_params.height = h;
    nvds_add_obj_meta_to_frame(fm, obj, NULL);
    return obj;
}

static NvDsLabelInfo *label_with_id(NvDsObjectMeta *obj, guint label_id)
{
    for (GList *c = obj->classifier_meta_list; c; c = c->next) {
        NvDsClassifierMeta *cm = (NvDsClassifierMeta *)c->data;
        for (GList *l = cm ? cm->label_info_list : NULL; l; l = l->next) {
            NvDsLabelInfo *li = (NvDsLabelInfo *)l->data;
            if (li && li->label_id == label_id)
                return li;
        }
    }
    return NULL;
}

static gboolean parse_cfg(NvInferServerCfg *cfg, const char *path)
{
    nvinferserver_cfg_init(cfg);
    return nvinferserver_cfg_parse(cfg, path, NULL);
}

/* ---- Ensemble: Primary_Detector ---------------------------------------- */

static gboolean primary_once(const NvInferServerCfg *cfg, int mode, NvDsBatchMeta **out)
{
    GstBuffer *buf = gst_buffer_new();
    NvDsBatchMeta *batch = batch_with_frames(1, 1920, 1080);
    gboolean ok;
    g_mode = mode;
    ok = nvinferserver_ensemble_transform(cfg, ENSEMBLE_DIR "/config_infer_primary.txt", buf, batch,
                                          1920, 1080);
    g_mode = G_OK;
    gst_buffer_unref(buf);
    if (out)
        *out = batch;
    else
        nvds_destroy_batch_meta(batch);
    return ok;
}

static void test_primary_detector(void)
{
    const char *cfg_path = ENSEMBLE_DIR "/config_infer_primary.txt";
    NvInferServerCfg cfg;
    GstBuffer *buf = gst_buffer_new();
    NvDsBatchMeta *batch;
    NvDsObjectMeta *obj;

    CHECK(parse_cfg(&cfg, cfg_path), "parse upstream config_infer_primary.txt");
    CHECK(nvinferserver_ensemble_handles(&cfg), "Primary_Detector is scheduled by the ensemble");
    CHECK(!nvinferserver_yolo_handles(&cfg), "Primary_Detector is not YOLO");
    CHECK(cfg.num_detected_classes == 4 && near(cfg.pre_threshold, 0.4f), "primary postprocess");

    /* The primary graph is required. */
    unsetenv("TRITON_ENSEMBLE_PRIMARY_MODEL");
    CHECK(!primary_once(&cfg, G_OK, NULL), "primary without a model fails");
    setenv("TRITON_ENSEMBLE_PRIMARY_MODEL", "/no/such/primary.onnx", 1);
    CHECK(!primary_once(&cfg, G_OK, NULL), "primary with an absent model fails");
    setenv("TRITON_ENSEMBLE_PRIMARY_MODEL", FIXTURES "/triton_ensemble/primary.onnx", 1);
    CHECK(!primary_once(&cfg, G_RUN_FAILS, NULL), "primary run failure fails the batch");
    CHECK(!primary_once(&cfg, G_NO_OUTPUT, NULL), "primary without output_bbox fails");
    CHECK(!primary_once(&cfg, G_GRID_MISMATCH, NULL), "coverage/bbox grid mismatch fails");
    CHECK(!primary_once(&cfg, G_DEVICE_OUTPUT, &batch) || access("/dev/kfd", F_OK) == 0,
          "device output without a HIP device fails");
    nvds_destroy_batch_meta(batch);

    /* One detection per frame in frame pixels. */
    batch = batch_with_frames(2, 1920, 1080);
    CHECK(nvinferserver_ensemble_transform(&cfg, cfg_path, buf, batch, 0, 0), "primary runs");
    for (guint i = 0; i < 2; i++) {
        obj = first_obj(frame_at(batch, i));
        CHECK(obj_count(frame_at(batch, i)) == 1, "one detection per frame");
        if (!obj)
            continue;
        CHECK(obj->class_id == 0, "detected class 0");
        CHECK(obj->unique_component_id == 1, "detection carries infer_config.unique_id");
        CHECK(near(obj->confidence, 0.90f), "coverage is the confidence");
        CHECK(near(obj->rect_params.left, 480.f) && near(obj->rect_params.top, 270.f),
              "box origin is (cx - w/2, cy - h/2) in frame pixels");
        CHECK(near(obj->rect_params.width, 960.f) && near(obj->rect_params.height, 540.f),
              "box size is w,h in frame pixels");
    }
    nvds_destroy_batch_meta(batch);

    /* An empty object pool drops the detections; the next batch has them. */
    batch = batch_with_frames(1, 1920, 1080);
    g_no_obj_meta = 1;
    CHECK(nvinferserver_ensemble_transform(&cfg, cfg_path, buf, batch, 0, 0),
          "primary with an empty object pool");
    g_no_obj_meta = 0;
    CHECK(obj_count(frame_at(batch, 0)) == 0, "empty object pool attaches no detection");
    nvds_destroy_batch_meta(batch);
    batch = batch_with_frames(1, 1920, 1080);
    CHECK(nvinferserver_ensemble_transform(&cfg, cfg_path, buf, batch, 0, 0) &&
              obj_count(frame_at(batch, 0)) == 1,
          "the next batch gets its detection");
    nvds_destroy_batch_meta(batch);

    /* Without pipeline size the caller's size, then the source size, scales. */
    batch = batch_with_frames(1, 0, 0);
    CHECK(nvinferserver_ensemble_transform(&cfg, cfg_path, buf, batch, 640, 480),
          "primary on caller frame size");
    obj = first_obj(frame_at(batch, 0));
    CHECK(obj && near(obj->rect_params.width, 320.f) && near(obj->rect_params.height, 240.f),
          "box scales with the caller frame size");
    nvds_destroy_batch_meta(batch);
    batch = batch_with_frames(1, 0, 0);
    frame_at(batch, 0)->source_frame_width = 100;
    frame_at(batch, 0)->source_frame_height = 50;
    CHECK(nvinferserver_ensemble_transform(&cfg, cfg_path, buf, batch, 0, 0),
          "primary on source frame size");
    obj = first_obj(frame_at(batch, 0));
    CHECK(obj && near(obj->rect_params.width, 50.f) && near(obj->rect_params.height, 25.f),
          "box scales with the source frame size");
    nvds_destroy_batch_meta(batch);

    /* nms iou 0.5 per class; coverage above 1 and sub-pixel boxes dropped. */
    CHECK(primary_once(&cfg, G_NMS, &batch), "primary nms grid");
    {
        NvDsFrameMeta *fm = frame_at(batch, 0);
        int class0 = 0, class1 = 0;
        for (GList *o = fm->obj_meta_list; o; o = o->next) {
            NvDsObjectMeta *d = (NvDsObjectMeta *)o->data;
            if (d->class_id == 0) {
                class0++;
                CHECK(near(d->confidence, 0.9f), "the higher-scoring overlap survives");
            }
            if (d->class_id == 1)
                class1++;
        }
        CHECK(class0 == 1, "overlapping same-class boxes collapse to one");
        CHECK(class1 == 1, "the same box in another class is kept");
    }
    nvds_destroy_batch_meta(batch);
    CHECK(primary_once(&cfg, G_MANY, &batch), "primary many");
    CHECK(obj_count(frame_at(batch, 0)) == 20, "nms topk 20");
    nvds_destroy_batch_meta(batch);

    /* num_detected_classes limits the classes read; class 1 is then ignored. */
    cfg.num_detected_classes = 1;
    CHECK(primary_once(&cfg, G_NMS, &batch), "primary one class");
    CHECK(obj_count(frame_at(batch, 0)) == 1, "only class 0 is decoded");
    nvds_destroy_batch_meta(batch);
    cfg.num_detected_classes = 4;

    /* A threshold above the coverage keeps the frame empty; 0 means 0.4. */
    cfg.pre_threshold = 0.95f;
    CHECK(primary_once(&cfg, G_OK, &batch), "primary with a high threshold");
    CHECK(obj_count(frame_at(batch, 0)) == 0, "coverage below pre_threshold is dropped");
    nvds_destroy_batch_meta(batch);
    cfg.pre_threshold = 0.f;
    cfg.unique_id = 0;
    CHECK(primary_once(&cfg, G_OK, &batch), "primary default threshold");
    obj = first_obj(frame_at(batch, 0));
    CHECK(obj && obj->unique_component_id == 1, "default primary gie id is 1");
    nvds_destroy_batch_meta(batch);

    batch = batch_with_frames(1, 1, 1);
    CHECK(!nvinferserver_ensemble_transform(NULL, cfg_path, buf, batch, 1, 1), "NULL cfg");
    CHECK(!nvinferserver_ensemble_transform(&cfg, cfg_path, NULL, batch, 1, 1), "NULL buffer");
    CHECK(!nvinferserver_ensemble_transform(&cfg, cfg_path, buf, NULL, 1, 1), "NULL batch");
    CHECK(!nvinferserver_ensemble_handles(NULL), "NULL cfg is not the ensemble");
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

/* ---- Ensemble: triton_custom_backend_ensemble -------------------------- */

static void set_secondary_env(void)
{
    setenv("TRITON_ENSEMBLE_PROCESSOR_SO", NVINFERSERVER_ENSEMBLE_PROCESSOR, 1);
    setenv("TRITON_ENSEMBLE_BACKEND_SO", NVINFERSERVER_ENSEMBLE_BACKEND, 1);
    setenv("TRITON_ENSEMBLE_VEHICLE_MAKE_MODEL", FIXTURES "/triton_ensemble/vehicle_make.onnx", 1);
    setenv("TRITON_ENSEMBLE_VEHICLE_TYPE_MODEL", FIXTURES "/triton_ensemble/vehicle_type.onnx", 1);
}

static gboolean run_secondary(const NvInferServerCfg *cfg, const char *cfg_path, int mode)
{
    GstBuffer *buf = gst_buffer_new();
    NvDsBatchMeta *batch = batch_with_frames(1, 1920, 1080);
    gboolean ok;
    add_obj(batch, frame_at(batch, 0), 1, 0, 0.f, 0.f, 400.f, 400.f);
    g_mode = mode;
    ok = nvinferserver_ensemble_transform(cfg, cfg_path, buf, batch, 1920, 1080);
    g_mode = G_OK;
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
    return ok;
}

static void test_ensemble_secondary(void)
{
    const char *cfg_path = ENSEMBLE_DIR "/config_infer_secondary_ensemble.txt";
    char dir[] = "/tmp/nvinferserver-ens-XXXXXX";
    char bare_cfg[256];
    NvInferServerCfg cfg;
    GstBuffer *buf;
    NvDsBatchMeta *batch;
    NvDsObjectMeta *big, *small, *other_gie, *other_class, *second;

    CHECK(parse_cfg(&cfg, cfg_path), "parse upstream config_infer_secondary_ensemble.txt");
    CHECK(nvinferserver_ensemble_handles(&cfg), "the ensemble model is scheduled");
    CHECK(cfg.operate_on_gie_id == 1 && cfg.min_object_width == 128, "secondary input_control");

    /* Each required piece is a hard failure. */
    set_secondary_env();
    unsetenv("TRITON_ENSEMBLE_PROCESSOR_SO");
    CHECK(!run_secondary(&cfg, cfg_path, G_OK), "missing processor library fails");
    setenv("TRITON_ENSEMBLE_PROCESSOR_SO", "/no/such/libprocessor.so", 1);
    CHECK(!run_secondary(&cfg, cfg_path, G_OK), "unloadable processor library fails");
    setenv("TRITON_ENSEMBLE_PROCESSOR_SO", NVINFERSERVER_ENSEMBLE_BACKEND, 1);
    CHECK(!run_secondary(&cfg, cfg_path, G_OK),
          "library without CreateInferServerCustomProcess fails");
    set_secondary_env();
    unsetenv("TRITON_ENSEMBLE_BACKEND_SO");
    CHECK(!run_secondary(&cfg, cfg_path, G_OK), "missing backend library fails");
    set_secondary_env();
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    snprintf(bare_cfg, sizeof bare_cfg, "%s/config.txt", dir);
    CHECK(!run_secondary(&cfg, bare_cfg, G_OK), "config without the backend model repo fails");
    CHECK(!run_secondary(&cfg, NULL, G_OK), "no config path: no backend model repo");
    setenv("TRITON_ENSEMBLE_BACKEND_SO", "/no/such/libtriton_recommended.so", 1);
    CHECK(!run_secondary(&cfg, cfg_path, G_OK), "unloadable backend library fails");
    setenv("TRITON_ENSEMBLE_BACKEND_SO", NVINFERSERVER_ENSEMBLE_PROCESSOR, 1);
    CHECK(!run_secondary(&cfg, cfg_path, G_OK), "library without TRITONBACKEND entry points fails");
    set_secondary_env();
    unsetenv("TRITON_ENSEMBLE_VEHICLE_TYPE_MODEL");
    CHECK(!run_secondary(&cfg, cfg_path, G_OK), "missing classifier model fails");
    setenv("TRITON_ENSEMBLE_VEHICLE_TYPE_MODEL", "/no/such/vehicle_type.onnx", 1);
    CHECK(!run_secondary(&cfg, cfg_path, G_OK), "absent classifier model fails");
    set_secondary_env();
    CHECK(!run_secondary(&cfg, cfg_path, G_RUN_FAILS), "classifier run failure fails");

    /* Nothing that passes input_control: success, nothing attached. */
    buf = gst_buffer_new();
    batch = batch_with_frames(1, 1920, 1080);
    small = add_obj(batch, frame_at(batch, 0), 1, 0, 0.f, 0.f, 100.f, 100.f);
    CHECK(nvinferserver_ensemble_transform(&cfg, cfg_path, buf, batch, 1920, 1080),
          "no eligible object is not an error");
    CHECK(small->classifier_meta_list == NULL, "object below bbox_filter is not classified");
    nvds_destroy_batch_meta(batch);

    /* Make peaks at ford, type at coupe, both 0.80. */
    batch = batch_with_frames(2, 1920, 1080);
    big = add_obj(batch, frame_at(batch, 0), 1, 0, 100.f, 100.f, 400.f, 300.f);
    small = add_obj(batch, frame_at(batch, 0), 1, 0, 0.f, 0.f, 127.f, 400.f);
    other_gie = add_obj(batch, frame_at(batch, 0), 2, 0, 0.f, 0.f, 400.f, 400.f);
    other_class = add_obj(batch, frame_at(batch, 0), 1, 2, 0.f, 0.f, 400.f, 400.f);
    second = add_obj(batch, frame_at(batch, 1), 1, 0, 10.f, 10.f, 200.f, 200.f);
    CHECK(nvinferserver_ensemble_transform(&cfg, cfg_path, buf, batch, 1920, 1080),
          "ensemble classifies");
    {
        NvDsObjectMeta *hits[] = {big, second};
        for (size_t i = 0; i < G_N_ELEMENTS(hits); i++) {
            NvDsLabelInfo *make = label_with_id(hits[i], 0);
            NvDsLabelInfo *type = label_with_id(hits[i], 1);
            CHECK(make && strcmp(make->result_label, "ford") == 0, "VEHICLE_MAKE label ford");
            CHECK(make && near(make->result_prob, 0.80f), "VEHICLE_MAKE probability");
            CHECK(type && strcmp(type->result_label, "coupe") == 0, "VEHICLE_TYPE label coupe");
            CHECK(type && near(type->result_prob, 0.80f), "VEHICLE_TYPE probability");
        }
    }
    CHECK(small->classifier_meta_list == NULL, "min_width filter");
    CHECK(other_gie->classifier_meta_list == NULL, "operate_on_gie_id filter");
    CHECK(other_class->classifier_meta_list == NULL, "operate_on_class_ids filter");
    nvds_destroy_batch_meta(batch);

    /* Secondary mode batches every object: two objects of one frame share a
     * stream id (gstnvinferserver_impl.cpp processObjects/addBatchOptions) and
     * the sample processor attaches each result by batch index. Both get it. */
    batch = batch_with_frames(1, 1920, 1080);
    big = add_obj(batch, frame_at(batch, 0), 1, 0, 100.f, 100.f, 400.f, 300.f);
    second = add_obj(batch, frame_at(batch, 0), 1, 0, 600.f, 100.f, 300.f, 300.f);
    CHECK(nvinferserver_ensemble_transform(&cfg, cfg_path, buf, batch, 1920, 1080),
          "two objects of one frame are classified in one batch");
    {
        NvDsObjectMeta *hits[] = {big, second};
        for (size_t i = 0; i < G_N_ELEMENTS(hits); i++) {
            NvDsLabelInfo *make = label_with_id(hits[i], 0);
            NvDsLabelInfo *type = label_with_id(hits[i], 1);
            CHECK(make && strcmp(make->result_label, "ford") == 0,
                  "same-frame object: VEHICLE_MAKE ford");
            CHECK(type && strcmp(type->result_label, "coupe") == 0,
                  "same-frame object: VEHICLE_TYPE coupe");
        }
    }
    nvds_destroy_batch_meta(batch);
    CHECK(!run_secondary(&cfg, cfg_path, G_NO_OUTPUT), "classifier without 20/6 scores fails");
    CHECK(!run_secondary(&cfg, cfg_path, G_DEVICE_OUTPUT) || access("/dev/kfd", F_OK) == 0,
          "classifier device output without a HIP device fails");

    /* No class filter, gie -1, default 128x128 bbox_filter. */
    cfg.n_operate_on_class_ids = 0;
    cfg.operate_on_gie_id = -1;
    cfg.min_object_width = 0;
    cfg.min_object_height = 0;
    cfg.unique_id = 0;
    batch = batch_with_frames(1, 0, 0);
    other_gie = add_obj(batch, frame_at(batch, 0), 7, 3, 0.f, 0.f, 128.f, 128.f);
    small = add_obj(batch, frame_at(batch, 0), 7, 3, 0.f, 0.f, 128.f, 127.f);
    CHECK(nvinferserver_ensemble_transform(&cfg, cfg_path, buf, batch, 1280, 720),
          "unfiltered ensemble classifies");
    CHECK(label_with_id(other_gie, 0) != NULL, "any GIE and class is classified without filters");
    CHECK(small->classifier_meta_list == NULL, "default bbox_filter height is 128");
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

/* ---- YOLO --------------------------------------------------------------- */

static void make_yolo_layout(const char *dir, gboolean with_model, const char *processor)
{
    char p[512];
    snprintf(p, sizeof p, "%s/triton_model_repo/yolov3-10_onnx/1", dir);
    g_mkdir_with_parents(p, 0755);
    snprintf(p, sizeof p, "%s/nvdsinferserver_custom_impl_yolo", dir);
    g_mkdir_with_parents(p, 0755);
    if (with_model) {
        snprintf(p, sizeof p, "%s/triton_model_repo/yolov3-10_onnx/1/yolov3-10.onnx", dir);
        CHECK(symlink(FIXTURES "/triton_yolo/yolov3-10.onnx", p) == 0, "link model");
    }
    if (processor) {
        snprintf(p, sizeof p,
                 "%s/nvdsinferserver_custom_impl_yolo/libnvdstriton_custom_impl_yolo.so", dir);
        CHECK(symlink(processor, p) == 0, "link processor");
    }
    snprintf(p, sizeof p, "%s/config.txt", dir);
    CHECK(symlink(YOLO_DIR "/config_triton_inferserver_primary_yolov3_onnx_custom.txt", p) == 0,
          "link config");
}

static void expect_yolo_boxes(NvDsFrameMeta *fm, const char *tag)
{
    /* person 115,80,175,160 and car 160,40,205,100 (top, left, bottom, right). */
    static const struct {
        gint class_id;
        const char *label;
        float top, left, height, width;
    } want[] = {{0, "person", 115.f, 80.f, 60.f, 80.f}, {2, "car", 160.f, 40.f, 45.f, 60.f}};
    CHECK(obj_count(fm) == 2, tag);
    for (size_t i = 0; i < G_N_ELEMENTS(want); i++) {
        gboolean found = FALSE;
        for (GList *o = fm ? fm->obj_meta_list : NULL; o; o = o->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)o->data;
            if (obj->class_id != want[i].class_id)
                continue;
            found = TRUE;
            CHECK(strcmp(obj->obj_label, want[i].label) == 0, "coco label");
            CHECK(near(obj->confidence, 0.90f), "score from ExpandDims_3");
            CHECK(obj->unique_component_id == 1, "unique id from config");
            CHECK(near(obj->rect_params.top, want[i].top) &&
                      near(obj->rect_params.left, want[i].left) &&
                      near(obj->rect_params.height, want[i].height) &&
                      near(obj->rect_params.width, want[i].width),
                  tag);
        }
        CHECK(found, "expected class present");
    }
}

static gboolean yolo_once(const NvInferServerCfg *cfg, const char *cfg_path, int mode, gint w,
                          gint h)
{
    GstBuffer *buf = gst_buffer_new();
    NvDsBatchMeta *batch = batch_with_frames(1, (guint)w, (guint)h);
    gboolean ok;
    g_mode = mode;
    ok = nvinferserver_yolo_transform(cfg, cfg_path, buf, batch, w, h);
    g_mode = G_OK;
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
    return ok;
}

static void test_yolo(void)
{
    char ok_dir[] = "/tmp/nvinferserver-yolo-XXXXXX";
    char no_model[] = "/tmp/nvinferserver-yolo-nomodel-XXXXXX";
    char no_proc[] = "/tmp/nvinferserver-yolo-noproc-XXXXXX";
    char bad_proc[] = "/tmp/nvinferserver-yolo-badproc-XXXXXX";
    char cfg_path[256];
    NvInferServerCfg cfg;
    GstBuffer *buf = gst_buffer_new();
    NvDsBatchMeta *batch;

    CHECK(mkdtemp(ok_dir) && mkdtemp(no_model) && mkdtemp(no_proc) && mkdtemp(bad_proc), "mkdtemp");
    make_yolo_layout(ok_dir, TRUE, NVINFERSERVER_YOLO_PROCESSOR);
    make_yolo_layout(no_model, FALSE, NVINFERSERVER_YOLO_PROCESSOR);
    make_yolo_layout(no_proc, TRUE, NULL);
    make_yolo_layout(bad_proc, TRUE, NVINFERSERVER_ENSEMBLE_BACKEND);

    snprintf(cfg_path, sizeof cfg_path, "%s/config.txt", ok_dir);
    CHECK(parse_cfg(&cfg, cfg_path), "parse upstream yolov3 config");
    CHECK(nvinferserver_yolo_handles(&cfg), "yolov3-10_onnx is scheduled by the YOLO path");
    CHECK(!nvinferserver_ensemble_handles(&cfg), "yolov3-10_onnx is not the ensemble");
    CHECK(!nvinferserver_yolo_handles(NULL), "NULL cfg is not YOLO");

    batch = batch_with_frames(1, 320, 320);
    CHECK(!nvinferserver_yolo_transform(&cfg, NULL, buf, batch, 320, 320), "no config path");
    CHECK(!nvinferserver_yolo_transform(&cfg, "", buf, batch, 320, 320), "empty config path");
    CHECK(!nvinferserver_yolo_transform(NULL, cfg_path, buf, batch, 320, 320), "NULL cfg");
    CHECK(!nvinferserver_yolo_transform(&cfg, cfg_path, NULL, batch, 320, 320), "NULL buffer");
    CHECK(!nvinferserver_yolo_transform(&cfg, cfg_path, buf, NULL, 320, 320), "NULL batch");
    nvds_destroy_batch_meta(batch);
    snprintf(cfg_path, sizeof cfg_path, "%s/config.txt", no_model);
    CHECK(!yolo_once(&cfg, cfg_path, G_OK, 320, 320), "absent model in the repository fails");
    snprintf(cfg_path, sizeof cfg_path, "%s/config.txt", no_proc);
    CHECK(!yolo_once(&cfg, cfg_path, G_OK, 320, 320), "absent custom_lib fails");
    snprintf(cfg_path, sizeof cfg_path, "%s/config.txt", bad_proc);
    CHECK(!yolo_once(&cfg, cfg_path, G_OK, 320, 320),
          "custom_lib without CreateInferServerCustomProcess fails");

    snprintf(cfg_path, sizeof cfg_path, "%s/config.txt", ok_dir);
    CHECK(!yolo_once(&cfg, cfg_path, G_RUN_FAILS, 320, 320), "yolo run failure fails");
    CHECK(!yolo_once(&cfg, cfg_path, G_NO_OUTPUT, 320, 320), "missing concat_2 indices fails");
    CHECK(!yolo_once(&cfg, cfg_path, G_DEVICE_OUTPUT, 320, 320) || access("/dev/kfd", F_OK) == 0,
          "device output without a HIP device fails");

    /* image_shape is [height, width] of the frame; boxes are attached as is. */
    batch = batch_with_frames(1, 1920, 1080);
    g_image_shape_seen = 0;
    CHECK(nvinferserver_yolo_transform(&cfg, cfg_path, buf, batch, 1920, 1080), "yolo 1080p");
    CHECK(g_image_shape_seen == 1 && near(g_image_shape[0], 1080.f) &&
              near(g_image_shape[1], 1920.f),
          "image_shape = [1080, 1920]");
    expect_yolo_boxes(frame_at(batch, 0), "yolo boxes");
    nvds_destroy_batch_meta(batch);

    /* No frame size: the sample's 1920x1080 stream is assumed. */
    batch = batch_with_frames(1, 0, 0);
    CHECK(nvinferserver_yolo_transform(&cfg, cfg_path, buf, batch, 0, 0), "yolo default size");
    CHECK(near(g_image_shape[0], 1080.f) && near(g_image_shape[1], 1920.f),
          "default image_shape = [1080, 1920]");
    nvds_destroy_batch_meta(batch);

    /* A surface on the buffer supplies image_shape per batch slot. */
    {
        GQuark q = g_quark_from_static_string("nvbufsurface");
        NvBufSurface surf;
        NvBufSurfaceParams params[2];
        memset(&surf, 0, sizeof surf);
        memset(params, 0, sizeof params);
        params[0].width = 640;
        params[0].height = 480;
        params[1].width = 320;
        params[1].height = 240;
        surf.surfaceList = params;
        surf.numFilled = 2;
        surf.batchSize = 2;
        gst_mini_object_set_qdata(GST_MINI_OBJECT(buf), q, &surf, NULL);
        batch = batch_with_frames(2, 0, 0);
        g_image_shape_seen = 0;
        CHECK(nvinferserver_yolo_transform(&cfg, cfg_path, buf, batch, 1920, 1080), "yolo surface");
        CHECK(g_image_shape_seen == 2, "one run per frame");
        CHECK(near(g_image_shape[0], 240.f) && near(g_image_shape[1], 320.f),
              "slot 1 image_shape from its surface params");
        expect_yolo_boxes(frame_at(batch, 0), "surface slot 0 boxes");
        expect_yolo_boxes(frame_at(batch, 1), "surface slot 1 boxes");
        nvds_destroy_batch_meta(batch);
        gst_mini_object_set_qdata(GST_MINI_OBJECT(buf), q, NULL, NULL);
    }
    gst_buffer_unref(buf);
}

/* ---- Element ------------------------------------------------------------ */

static GstPadProbeReturn count_objs(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    int *objs = (int *)user;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(GST_PAD_PROBE_INFO_BUFFER(info));
    (void)pad;
    for (GList *f = batch ? batch->frame_meta_list : NULL; f; f = f->next)
        *objs += (int)obj_count((NvDsFrameMeta *)f->data);
    return GST_PAD_PROBE_OK;
}

/* 0 on EOS, 1 on an error message. */
static int run_pipeline(const char *cfg_path, int *objs)
{
    char launch[1024];
    GError *err = NULL;
    GstElement *pipe, *sink;
    GstPad *pad;
    GstBus *bus;
    GstMessage *msg;
    int rc = -1;
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=2 ! video/x-raw,format=RGBA,width=320,height=320 ! "
             "nvinferserver config-file-path=%s ! fakesink name=sink sync=false",
             cfg_path);
    *objs = 0;
    pipe = gst_parse_launch(launch, &err);
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return -1;
    }
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_objs, objs, NULL);
    gst_object_unref(pad);
    gst_object_unref(sink);
    bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    msg = gst_bus_timed_pop_filtered(bus, 60 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    if (msg) {
        rc = GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS ? 0 : 1;
        gst_message_unref(msg);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    return rc;
}

static void test_element(void)
{
    char ok_dir[] = "/tmp/nvinferserver-yolo-el-XXXXXX";
    char bad_dir[] = "/tmp/nvinferserver-yolo-elbad-XXXXXX";
    char path[256];
    int objs = 0;
    CHECK(mkdtemp(ok_dir) && mkdtemp(bad_dir), "mkdtemp element");
    make_yolo_layout(ok_dir, TRUE, NVINFERSERVER_YOLO_PROCESSOR);
    make_yolo_layout(bad_dir, FALSE, NULL);

    snprintf(path, sizeof path, "%s/config.txt", ok_dir);
    CHECK(run_pipeline(path, &objs) == 0, "yolo element reaches EOS");
    CHECK(objs == 4, "yolo element attaches the person and car boxes on both frames");

    snprintf(path, sizeof path, "%s/config.txt", bad_dir);
    CHECK(run_pipeline(path, &objs) == 1, "yolo element without its model posts an error");

    setenv("TRITON_ENSEMBLE_PRIMARY_MODEL", FIXTURES "/triton_ensemble/primary.onnx", 1);
    CHECK(run_pipeline(ENSEMBLE_DIR "/config_infer_primary.txt", &objs) == 0,
          "ensemble primary element reaches EOS");
    CHECK(objs == 2, "ensemble primary attaches one detection per frame");
    unsetenv("TRITON_ENSEMBLE_PRIMARY_MODEL");
    CHECK(run_pipeline(ENSEMBLE_DIR "/config_infer_primary.txt", &objs) == 1,
          "ensemble primary element without its graph posts an error");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    unsetenv("MAINSTREAM_MXR_CACHE");
    mock_mgx_install(sample_graph);
    CHECK(gst_nvinferserver_register(NULL), "register");
    test_primary_detector();
    test_ensemble_secondary();
    test_yolo();
    test_element();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinferserver_triton_samples: all checks passed\n");
    return 0;
}
