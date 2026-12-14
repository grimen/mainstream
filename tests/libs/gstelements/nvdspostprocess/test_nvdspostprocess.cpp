/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdspostprocess (packet nvds-pre-postprocess).
 *
 * Derived BEFORE implementation from:
 *   DS 9.1 gst-nvdspostprocess GObject table (gpu-id, postprocesslib-name,
 *     postprocesslib-config-file, preprocessor-support)
 *   config_detector.yml (network-type, num-detected-classes, output-blob-names)
 *   includes/gstnvdsinfer.h NvDsInferTensorMeta (NVDSINFER_TENSOR_OUTPUT_META)
 *   includes/nvdsmeta.h object meta attach
 *
 * v1 CPU parse: a documented dummy detector tensor of 6 floats
 *   [left, top, width, height, confidence, class_id] yields ≥1 NvDsObjectMeta.
 */
#include <glib/gstdio.h>
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>
#include <dlfcn.h>
#include <math.h>

#include "gstnvdsmeta.h"
#include "gstnvdspostprocess.h"
#include "nvdsmeta.h"
#include "nvds_roi_meta.h"
#include "postprocess_cfg.h"
#include "postprocess_parse.h"

#ifndef POSTPROCESS_FIXTURE_DIR
#define POSTPROCESS_FIXTURE_DIR "."
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstElement *make_post(void)
{
    GstElement *e = gst_element_factory_make("nvdspostprocess", NULL);
    CHECK(e != NULL, "nvdspostprocess factory");
    return e;
}

static const char *k_md_props[] = {
    "gpu-id",
    "postprocesslib-name",
    "postprocesslib-config-file",
    "preprocessor-support",
};

static void test_factory_name(void)
{
    GstElement *e = make_post();
    if (e)
        gst_object_unref(e);
}

static void test_md_property_names_present(void)
{
    GstElement *e = make_post();
    if (!e)
        return;
    GObjectClass *klass = G_OBJECT_GET_CLASS(e);
    for (size_t i = 0; i < G_N_ELEMENTS(k_md_props); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, k_md_props[i]);
        CHECK(ps != NULL, k_md_props[i]);
    }
    CHECK(g_object_class_find_property(klass, "onnx-backend") == NULL, "no invented GObject key");
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_post();
    if (!e)
        return;
    guint gpu = 99;
    gboolean pre = TRUE;
    gchar *lib = (gchar *)"x", *cfg = (gchar *)"x";
    g_object_get(e, "gpu-id", &gpu, "preprocessor-support", &pre, "postprocesslib-name", &lib,
                 "postprocesslib-config-file", &cfg, NULL);
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(pre == FALSE, "preprocessor-support default false");
    CHECK(lib == NULL || lib[0] == 0, "postprocesslib-name default empty");
    CHECK(cfg == NULL || cfg[0] == 0, "postprocesslib-config-file default empty");
    g_free(lib);
    g_free(cfg);
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_post();
    if (!e)
        return;
    guint gpu = 0;
    gboolean pre = FALSE;
    gchar *lib = NULL, *cfg = NULL;
    g_object_set(e, "gpu-id", 1, "preprocessor-support", TRUE, "postprocesslib-name",
                 "/tmp/libpost.so", "postprocesslib-config-file", "/tmp/det.yml", NULL);
    g_object_get(e, "gpu-id", &gpu, "preprocessor-support", &pre, "postprocesslib-name", &lib,
                 "postprocesslib-config-file", &cfg, NULL);
    CHECK(gpu == 1, "gpu-id roundtrip");
    CHECK(pre == TRUE, "preprocessor-support roundtrip");
    CHECK(lib && strstr(lib, "libpost.so"), "postprocesslib-name roundtrip");
    CHECK(cfg && strstr(cfg, "det.yml"), "postprocesslib-config-file roundtrip");
    g_free(lib);
    g_free(cfg);
    gst_object_unref(e);
}

static void test_config_yaml(void)
{
    GstElement *e = make_post();
    if (!e)
        return;
    char path[512];
    snprintf(path, sizeof path, "%s/config_detector.yml", POSTPROCESS_FIXTURE_DIR);
    g_object_set(e, "postprocesslib-config-file", path, NULL);
    gchar *got = NULL;
    g_object_get(e, "postprocesslib-config-file", &got, NULL);
    CHECK(got && strstr(got, "config_detector.yml"), "config stored");
    g_free(got);
    gst_object_unref(e);
}

static void test_config_ini_unknown_continues(void)
{
    GstElement *e = make_post();
    if (!e)
        return;
    char path[512];
    snprintf(path, sizeof path, "%s/config_detector.txt", POSTPROCESS_FIXTURE_DIR);
    g_object_set(e, "postprocesslib-config-file", path, NULL);
    gst_object_unref(e);
}

static void wait_eos(GstElement *pipe, const char *tag, GstClockTime to)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, tag);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, to, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    CHECK(msg != NULL, tag);
    if (msg) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "%s error: %s (%s)\n", tag, e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            CHECK(0, tag);
        }
        else {
            CHECK(GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, tag);
        }
        gst_message_unref(msg);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
}

static void dummy_tensor_free(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    NvDsInferTensorMeta *tm = (NvDsInferTensorMeta *)um->user_meta_data;
    if (!tm)
        return;
    if (tm->output_layers_info) {
        g_free((gpointer)tm->output_layers_info[0].layerName);
        g_free(tm->output_layers_info[0].buffer);
        g_free(tm->output_layers_info);
    }
    g_free(tm->out_buf_ptrs_host);
    g_free(tm);
    um->user_meta_data = NULL;
}

/* Documented v1 dummy detector tensor: 6 FP32 values
 * [left, top, width, height, confidence, class_id]. */
static GstPadProbeReturn attach_dummy_tensor(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    (void)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch) {
        batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
        fm->source_frame_width = 64;
        fm->source_frame_height = 64;
        nvds_add_frame_meta_to_batch(batch, fm);
        NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                               nvds_batch_meta_release_func);
        if (m)
            m->meta_type = NVDS_BATCH_GST_META;
    }
    if (!batch->frame_meta_list)
        return GST_PAD_PROBE_OK;
    NvDsFrameMeta *frame = (NvDsFrameMeta *)batch->frame_meta_list->data;
    for (GList *l = frame->frame_user_meta_list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (um && um->base_meta.meta_type == NVDSINFER_TENSOR_OUTPUT_META)
            return GST_PAD_PROBE_OK;
    }
    NvDsInferTensorMeta *tm = g_new0(NvDsInferTensorMeta, 1);
    tm->unique_id = 1;
    tm->num_output_layers = 1;
    tm->output_layers_info = g_new0(NvDsInferLayerInfo, 1);
    tm->output_layers_info[0].dataType = FLOAT;
    tm->output_layers_info[0].inferDims.numDims = 2;
    tm->output_layers_info[0].inferDims.d[0] = 1;
    tm->output_layers_info[0].inferDims.d[1] = 6;
    tm->output_layers_info[0].inferDims.numElements = 6;
    tm->output_layers_info[0].layerName = g_strdup("output");
    float *det = g_new0(float, 6);
    det[0] = 10.f;
    det[1] = 20.f;
    det[2] = 30.f;
    det[3] = 40.f;
    det[4] = 0.9f;
    det[5] = 0.f;
    tm->output_layers_info[0].buffer = det;
    tm->out_buf_ptrs_host = g_new0(void *, 1);
    tm->out_buf_ptrs_host[0] = det;
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
    um->user_meta_data = tm;
    um->base_meta.meta_type = (NvDsMetaType)NVDSINFER_TENSOR_OUTPUT_META;
    um->base_meta.release_func = dummy_tensor_free;
    nvds_add_user_meta_to_frame(frame, um);
    return GST_PAD_PROBE_OK;
}

typedef struct {
    int objs;
    int box_ok;
} ObjAcc;

static GstPadProbeReturn count_objs(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    ObjAcc *acc = (ObjAcc *)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (GList *f = batch->frame_meta_list; f; f = f->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)f->data;
        if (!fm)
            continue;
        for (GList *o = fm->obj_meta_list; o; o = o->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)o->data;
            acc->objs++;
            if (obj && obj->rect_params.left == 10.f && obj->rect_params.top == 20.f &&
                obj->rect_params.width == 30.f && obj->rect_params.height == 40.f)
                acc->box_ok = 1;
        }
    }
    return GST_PAD_PROBE_OK;
}

static void test_dummy_tensor_object(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/config_detector.yml", POSTPROCESS_FIXTURE_DIR);
    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=3 pattern=ball ! "
             "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
             "nvdspostprocess name=post postprocesslib-config-file=%s ! "
             "fakesink sync=false",
             path);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "parse nvdspostprocess");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    GstElement *post = gst_bin_get_by_name(GST_BIN(pipe), "post");
    CHECK(post != NULL, "named postprocess");
    GstPad *sink = post ? gst_element_get_static_pad(post, "sink") : NULL;
    GstPad *src = post ? gst_element_get_static_pad(post, "src") : NULL;
    ObjAcc acc;
    memset(&acc, 0, sizeof acc);
    if (sink)
        gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, attach_dummy_tensor, NULL, NULL);
    if (src)
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, count_objs, &acc, NULL);
    wait_eos(pipe, "postprocess dummy tensor EOS", 20 * GST_SECOND);
    CHECK(acc.objs >= 1, "≥1 object meta from dummy tensor");
    CHECK(acc.box_ok, "object box matches dummy [10,20,30,40]");
    if (sink)
        gst_object_unref(sink);
    if (src)
        gst_object_unref(src);
    if (post)
        gst_object_unref(post);
    gst_object_unref(pipe);
}

static void test_dummy_eos(void)
{
    GError *err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=4 pattern=ball ! "
                         "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
                         "nvdspostprocess name=post ! fakesink sync=false",
                         &err);
    CHECK(pipe != NULL, "parse dummy postprocess");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    wait_eos(pipe, "dummy postprocess EOS", 15 * GST_SECOND);
    gst_object_unref(pipe);
}

static NvDsBatchMeta *make_batch(NvDsFrameMeta **frame)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    *frame = nvds_acquire_frame_meta_from_pool(batch);
    (*frame)->source_frame_width = 128;
    (*frame)->source_frame_height = 128;
    nvds_add_frame_meta_to_batch(batch, *frame);
    return batch;
}

static NvDsInferTensorMeta make_tensor(guint id, const char *name, float *values, guint n)
{
    static NvDsInferLayerInfo layer;
    memset(&layer, 0, sizeof layer);
    layer.layerName = name;
    layer.dataType = FLOAT;
    layer.buffer = values;
    layer.inferDims.numDims = 1;
    layer.inferDims.d[0] = n;
    layer.inferDims.numElements = n;
    NvDsInferTensorMeta tensor;
    memset(&tensor, 0, sizeof tensor);
    tensor.unique_id = id;
    tensor.num_output_layers = 1;
    tensor.output_layers_info = &layer;
    return tensor;
}

/* DS detector config: class threshold precedes class-wise NMS, and an
 * unrelated GIE's tensor must not produce metadata. */
static void test_detector_contract(void)
{
    NvDsPostprocessCfg cfg;
    char path[512];
    snprintf(path, sizeof path, "%s/config_parity.yml", POSTPROCESS_FIXTURE_DIR);
    CHECK(nvdspostprocess_cfg_parse(&cfg, path), "detector contract config parses");
    NvDsFrameMeta *frame = NULL;
    NvDsBatchMeta *batch = make_batch(&frame);
    float detections[] = {
        10, 10, 20, 20, .95f, 0, 11, 11, 20, 20, .90f, 0,
        70, 70, 10, 10, .79f, 1, 80, 80, 10, 10, .85f, 1,
    };
    NvDsInferTensorMeta tensor = make_tensor(6, "output", detections, 24);
    tensor.output_layers_info[0].inferDims.numDims = 2;
    tensor.output_layers_info[0].inferDims.d[0] = 4;
    tensor.output_layers_info[0].inferDims.d[1] = 6;
    CHECK(nvdspostprocess_parse_tensor(batch, frame, &tensor, &cfg) == 0,
          "wrong GIE tensor is ignored");
    tensor.unique_id = 7;
    CHECK(nvdspostprocess_parse_tensor(batch, frame, &tensor, &cfg) == 2,
          "class filter and NMS retain two boxes");
    CHECK(g_list_length(frame->obj_meta_list) == 2, "two object metas attached");
    nvds_destroy_batch_meta(batch);
}

/* DS classifier config: secondary output annotates the input object; it
 * must not create a new detected object. */
static void test_classifier_contract(void)
{
    NvDsPostprocessCfg cfg;
    char path[512];
    snprintf(path, sizeof path, "%s/config_classifier.yml", POSTPROCESS_FIXTURE_DIR);
    CHECK(nvdspostprocess_cfg_parse(&cfg, path), "classifier contract config parses");
    NvDsFrameMeta *frame = NULL;
    NvDsBatchMeta *batch = make_batch(&frame);
    NvDsObjectMeta *target = nvds_acquire_obj_meta_from_pool(batch);
    target->class_id = 0;
    nvds_add_obj_meta_to_frame(frame, target, NULL);
    float scores[] = {.12f, .74f, .14f};
    NvDsInferTensorMeta tensor = make_tensor(8, "scores", scores, 3);
    CHECK(nvdspostprocess_parse_tensor_for_object(batch, frame, target, &tensor, &cfg) == 1,
          "classifier result attached to object");
    CHECK(g_list_length(frame->obj_meta_list) == 1, "classifier creates no object");
    NvDsClassifierMeta *cm = target->classifier_meta_list
                                 ? (NvDsClassifierMeta *)target->classifier_meta_list->data
                                 : NULL;
    CHECK(cm && cm->unique_component_id == 8, "classifier component ID");
    NvDsLabelInfo *label =
        cm && cm->label_info_list ? (NvDsLabelInfo *)cm->label_info_list->data : NULL;
    CHECK(label && label->result_class_id == 1, "best classifier class");
    CHECK(label && !strcmp(label->result_label, "truck"), "relative label file loaded");
    CHECK(label && label->result_prob == .74f, "classifier confidence");
    nvds_destroy_batch_meta(batch);
}

/* A [classes,height,width] probability tensor becomes the public DeepStream
 * segmentation metadata, with class-major probabilities and a pixel map. */
static void test_segmentation_contract(void)
{
    NvDsPostprocessCfg cfg;
    char path[512];
    snprintf(path, sizeof path, "%s/config_segmentation.yml", POSTPROCESS_FIXTURE_DIR);
    CHECK(nvdspostprocess_cfg_parse(&cfg, path), "segmentation contract config parses");
    NvDsFrameMeta *frame = NULL;
    NvDsBatchMeta *batch = make_batch(&frame);
    float probs[] = {.9f, .1f, .2f, .8f, .1f, .9f, .8f, .2f};
    NvDsInferTensorMeta tensor = make_tensor(9, "mask", probs, 8);
    tensor.output_layers_info[0].inferDims.numDims = 3;
    tensor.output_layers_info[0].inferDims.d[0] = 2;
    tensor.output_layers_info[0].inferDims.d[1] = 2;
    tensor.output_layers_info[0].inferDims.d[2] = 2;
    CHECK(nvdspostprocess_parse_tensor(batch, frame, &tensor, &cfg) == 1,
          "segmentation meta attached");
    NvDsInferSegmentationMeta *seg = NULL;
    for (GList *l = frame->frame_user_meta_list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (um->base_meta.meta_type == NVDSINFER_SEGMENTATION_META)
            seg = (NvDsInferSegmentationMeta *)um->user_meta_data;
    }
    CHECK(seg && seg->classes == 2 && seg->width == 2 && seg->height == 2,
          "segmentation dimensions");
    CHECK(seg && seg->class_map[0] == 0 && seg->class_map[1] == 1 && seg->class_map[2] == 1 &&
              seg->class_map[3] == 0,
          "segmentation argmax class map");
    nvds_destroy_batch_meta(batch);

    batch = make_batch(&frame);
    NvDsObjectMeta *target = nvds_acquire_obj_meta_from_pool(batch);
    target->class_id = 0;
    nvds_add_obj_meta_to_frame(frame, target, NULL);
    CHECK(nvdspostprocess_parse_tensor_for_object(batch, frame, target, &tensor, &cfg) == 1,
          "secondary segmentation parsed");
    CHECK(frame->frame_user_meta_list == NULL && target->obj_user_meta_list != NULL,
          "secondary segmentation belongs to the target object");
    nvds_destroy_batch_meta(batch);
}

/* The public NvDsInferLayerInfo dataType and dimensions include FP16 and an
 * explicit batch dimension, which are common with device inference output. */
static void test_fp16_classifier_and_batched_segmentation(void)
{
    NvDsPostprocessCfg cfg;
    char path[512];
    snprintf(path, sizeof path, "%s/config_classifier.yml", POSTPROCESS_FIXTURE_DIR);
    CHECK(nvdspostprocess_cfg_parse(&cfg, path), "FP16 classifier config parses");
    NvDsFrameMeta *frame = NULL;
    NvDsBatchMeta *batch = make_batch(&frame);
    NvDsObjectMeta *target = nvds_acquire_obj_meta_from_pool(batch);
    target->class_id = 0;
    nvds_add_obj_meta_to_frame(frame, target, NULL);
    guint16 scores[] = {0x2e66, 0x3a66, 0x3266}; /* 0.1, 0.8, 0.2 */
    NvDsInferTensorMeta tensor = make_tensor(8, "scores", (float *)scores, 3);
    tensor.output_layers_info[0].dataType = HALF;
    CHECK(nvdspostprocess_parse_tensor_for_object(batch, frame, target, &tensor, &cfg) == 1,
          "FP16 classifier tensor decoded");
    NvDsClassifierMeta *cm = target->classifier_meta_list
                                 ? (NvDsClassifierMeta *)target->classifier_meta_list->data
                                 : NULL;
    NvDsLabelInfo *label =
        cm && cm->label_info_list ? (NvDsLabelInfo *)cm->label_info_list->data : NULL;
    CHECK(label && label->result_class_id == 1, "FP16 classifier argmax");
    nvds_destroy_batch_meta(batch);

    snprintf(path, sizeof path, "%s/config_segmentation.yml", POSTPROCESS_FIXTURE_DIR);
    CHECK(nvdspostprocess_cfg_parse(&cfg, path), "batched segmentation config parses");
    batch = make_batch(&frame);
    float probs[] = {.9f, .1f, .2f, .8f, .1f, .9f, .8f, .2f};
    tensor = make_tensor(9, "mask", probs, 8);
    tensor.output_layers_info[0].inferDims.numDims = 4;
    tensor.output_layers_info[0].inferDims.d[0] = 1;
    tensor.output_layers_info[0].inferDims.d[1] = 2;
    tensor.output_layers_info[0].inferDims.d[2] = 2;
    tensor.output_layers_info[0].inferDims.d[3] = 2;
    CHECK(nvdspostprocess_parse_tensor(batch, frame, &tensor, &cfg) == 1,
          "[1,C,H,W] segmentation tensor decoded");
    nvds_destroy_batch_meta(batch);
}

/* The shipped DS config_detector.yml names separate coverage and bbox grids.
 * A single confident cell must become one detector object. */
static void test_resnet_pair_contract(void)
{
    NvDsPostprocessCfg cfg;
    char path[512];
    snprintf(path, sizeof path, "%s/config_resnet.yml", POSTPROCESS_FIXTURE_DIR);
    CHECK(nvdspostprocess_cfg_parse(&cfg, path), "ResNet detector config parses");
    NvDsFrameMeta *frame = NULL;
    NvDsBatchMeta *batch = make_batch(&frame);
    float coverage[] = {.9f};
    float boxes[] = {0.f, 0.f, 10.f / 35.f, 20.f / 35.f};
    NvDsInferLayerInfo layers[2];
    memset(layers, 0, sizeof layers);
    layers[0].layerName = "output_cov/Sigmoid";
    layers[0].dataType = FLOAT;
    layers[0].buffer = coverage;
    layers[0].inferDims.numDims = 3;
    layers[0].inferDims.d[0] = 1;
    layers[0].inferDims.d[1] = 1;
    layers[0].inferDims.d[2] = 1;
    layers[0].inferDims.numElements = 1;
    layers[1].layerName = "output_bbox/BiasAdd";
    layers[1].dataType = FLOAT;
    layers[1].buffer = boxes;
    layers[1].inferDims.numDims = 3;
    layers[1].inferDims.d[0] = 4;
    layers[1].inferDims.d[1] = 1;
    layers[1].inferDims.d[2] = 1;
    layers[1].inferDims.numElements = 4;
    NvDsInferTensorMeta tensor;
    memset(&tensor, 0, sizeof tensor);
    tensor.unique_id = 10;
    tensor.num_output_layers = 2;
    tensor.output_layers_info = layers;
    tensor.network_info.width = 64;
    tensor.network_info.height = 64;
    CHECK(nvdspostprocess_parse_tensor(batch, frame, &tensor, &cfg) == 1,
          "coverage and bbox pair yields one object");
    NvDsObjectMeta *obj =
        frame->obj_meta_list ? (NvDsObjectMeta *)frame->obj_meta_list->data : NULL;
    CHECK(obj && obj->confidence == .9f && fabsf(obj->rect_params.width - 22.f) < .01f &&
              fabsf(obj->rect_params.height - 42.f) < .01f,
          "ResNet cell box scales from 64x64 network to 128x128 frame");
    nvds_destroy_batch_meta(batch);
}

/* Full-frame classification follows the Apache element contract: each frame
 * gets one full-frame object carrying classifier metadata. Two source frames
 * on one buffer keep their labels and geometry isolated. */
static GstPadProbeReturn attach_fullframe_tensors(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    (void)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf || gst_buffer_get_nvds_batch_meta(buf))
        return GST_PAD_PROBE_OK;
    NvDsBatchMeta *batch = nvds_create_batch_meta(2);
    for (int i = 0; i < 2; i++) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->source_id = i;
        frame->source_frame_width = 64u * (i + 1);
        frame->source_frame_height = 32u * (i + 1);
        nvds_add_frame_meta_to_batch(batch, frame);
        NvDsInferTensorMeta *tensor = g_new0(NvDsInferTensorMeta, 1);
        tensor->unique_id = 11;
        tensor->num_output_layers = 1;
        tensor->output_layers_info = g_new0(NvDsInferLayerInfo, 1);
        tensor->output_layers_info[0].layerName = g_strdup("scores");
        tensor->output_layers_info[0].dataType = FLOAT;
        tensor->output_layers_info[0].inferDims.numDims = 1;
        tensor->output_layers_info[0].inferDims.d[0] = 3;
        tensor->output_layers_info[0].inferDims.numElements = 3;
        float *scores = g_new(float, 3);
        scores[0] = .1f;
        scores[1] = .8f;
        scores[2] = .1f;
        tensor->output_layers_info[0].buffer = scores;
        NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
        um->user_meta_data = tensor;
        um->base_meta.meta_type = (NvDsMetaType)NVDSINFER_TENSOR_OUTPUT_META;
        um->base_meta.release_func = dummy_tensor_free;
        nvds_add_user_meta_to_frame(frame, um);
    }
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    if (meta)
        meta->meta_type = NVDS_BATCH_GST_META;
    return GST_PAD_PROBE_OK;
}

typedef struct {
    int frames, objects, labelled, visible;
} FullFrameAcc;

static GstPadProbeReturn inspect_fullframe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    FullFrameAcc *acc = (FullFrameAcc *)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (GList *f = batch->frame_meta_list; f; f = f->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)f->data;
        acc->frames++;
        for (GList *o = frame->obj_meta_list; o; o = o->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)o->data;
            acc->objects++;
            NvDsClassifierMeta *cm = obj->classifier_meta_list
                                         ? (NvDsClassifierMeta *)obj->classifier_meta_list->data
                                         : NULL;
            NvDsLabelInfo *label =
                cm && cm->label_info_list ? (NvDsLabelInfo *)cm->label_info_list->data : NULL;
            if (obj->class_id == -1 && obj->rect_params.width == frame->source_frame_width &&
                obj->rect_params.height == frame->source_frame_height && cm &&
                cm->unique_component_id == 11 && label && !strcmp(label->result_label, "truck"))
                acc->labelled++;
            if (obj->text_params.display_text && !strcmp(obj->text_params.display_text, "truck") &&
                obj->text_params.font_params.font_color.alpha > 0.f &&
                obj->text_params.font_params.font_size > 0 &&
                obj->text_params.font_params.font_name)
                acc->visible++;
        }
    }
    return GST_PAD_PROBE_OK;
}

static void test_fullframe_classifier_pipeline(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/config_fullframe.yml", POSTPROCESS_FIXTURE_DIR);
    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=1 ! video/x-raw,format=NV12,width=64,height=64 ! "
             "nvdspostprocess name=post postprocesslib-config-file=%s ! fakesink sync=false",
             path);
    GError *error = NULL;
    GstElement *pipe = gst_parse_launch(launch, &error);
    CHECK(pipe != NULL, "full-frame classifier pipeline parses");
    g_clear_error(&error);
    if (!pipe)
        return;
    GstElement *post = gst_bin_get_by_name(GST_BIN(pipe), "post");
    GstPad *sink = gst_element_get_static_pad(post, "sink");
    GstPad *src = gst_element_get_static_pad(post, "src");
    FullFrameAcc acc = {};
    gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, attach_fullframe_tensors, NULL, NULL);
    gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, inspect_fullframe, &acc, NULL);
    wait_eos(pipe, "full-frame classifier EOS", 15 * GST_SECOND);
    CHECK(acc.frames == 2 && acc.objects == 2 && acc.labelled == 2,
          "each source frame has its own full-frame classifier object");
    CHECK(acc.visible == 2, "full-frame classification text has a visible OSD style");
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(post);
    gst_object_unref(pipe);
}

static void test_multi_output_classifier(void)
{
    NvDsPostprocessCfg cfg;
    char path[512];
    snprintf(path, sizeof path, "%s/config_multi_classifier.yml", POSTPROCESS_FIXTURE_DIR);
    CHECK(nvdspostprocess_cfg_parse(&cfg, path), "multi-output classifier config parses");
    NvDsFrameMeta *frame = NULL;
    NvDsBatchMeta *batch = make_batch(&frame);
    NvDsObjectMeta *target = nvds_acquire_obj_meta_from_pool(batch);
    target->class_id = 0;
    nvds_add_obj_meta_to_frame(frame, target, NULL);
    float color[] = {.2f, .8f};
    float shape[] = {.1f, .2f, .7f};
    NvDsInferLayerInfo layers[2];
    memset(layers, 0, sizeof layers);
    layers[0].layerName = "color";
    layers[0].buffer = color;
    layers[0].dataType = FLOAT;
    layers[0].inferDims.numDims = 1;
    layers[0].inferDims.d[0] = 2;
    layers[0].inferDims.numElements = 2;
    layers[1].layerName = "shape";
    layers[1].buffer = shape;
    layers[1].dataType = FLOAT;
    layers[1].inferDims.numDims = 1;
    layers[1].inferDims.d[0] = 3;
    layers[1].inferDims.numElements = 3;
    NvDsInferTensorMeta tensor = {};
    tensor.unique_id = 12;
    tensor.num_output_layers = 2;
    tensor.output_layers_info = layers;
    CHECK(nvdspostprocess_parse_tensor_for_object(batch, frame, target, &tensor, &cfg) == 2,
          "two classifier attributes parsed");
    CHECK(g_list_length(target->classifier_meta_list) == 1,
          "one classifier metadata object holds both attributes");
    NvDsClassifierMeta *cm = target->classifier_meta_list
                                 ? (NvDsClassifierMeta *)target->classifier_meta_list->data
                                 : NULL;
    CHECK(cm && cm->num_labels == 2, "classifier metadata has two labels");
    NvDsLabelInfo *a =
        cm && cm->label_info_list ? (NvDsLabelInfo *)cm->label_info_list->data : NULL;
    NvDsLabelInfo *b = cm && cm->label_info_list && cm->label_info_list->next
                           ? (NvDsLabelInfo *)cm->label_info_list->next->data
                           : NULL;
    CHECK(a && a->label_id == 0 && a->result_class_id == 1 && !strcmp(a->result_label, "blue"),
          "first output label row");
    CHECK(b && b->label_id == 1 && b->result_class_id == 2 && !strcmp(b->result_label, "van"),
          "second output label row");
    nvds_destroy_batch_meta(batch);
}

static void test_nhwc_segmentation_threshold_and_copy(void)
{
    NvDsPostprocessCfg cfg;
    char path[512];
    snprintf(path, sizeof path, "%s/config_segmentation_bad_order.yml", POSTPROCESS_FIXTURE_DIR);
    CHECK(!nvdspostprocess_cfg_parse(&cfg, path), "invalid segmentation order rejected");
    snprintf(path, sizeof path, "%s/config_segmentation_bad_threshold.yml",
             POSTPROCESS_FIXTURE_DIR);
    CHECK(!nvdspostprocess_cfg_parse(&cfg, path), "out-of-range segmentation threshold rejected");
    snprintf(path, sizeof path, "%s/config_segmentation_nhwc.yml", POSTPROCESS_FIXTURE_DIR);
    CHECK(nvdspostprocess_cfg_parse(&cfg, path), "NHWC segmentation config parses");
    NvDsFrameMeta *frame = NULL;
    NvDsBatchMeta *batch = make_batch(&frame);
    float probs[] = {.9f, .1f, .1f, .8f, .4f, .5f, .7f, .2f, .3f, .65f, .2f, .2f};
    NvDsInferTensorMeta tensor = make_tensor(13, "mask", probs, 12);
    tensor.output_layers_info[0].inferDims.numDims = 3;
    tensor.output_layers_info[0].inferDims.d[0] = 2;
    tensor.output_layers_info[0].inferDims.d[1] = 3;
    tensor.output_layers_info[0].inferDims.d[2] = 2;
    CHECK(nvdspostprocess_parse_tensor(batch, frame, &tensor, &cfg) == 1,
          "non-square NHWC segmentation parsed");
    NvDsBatchMeta *copy = (NvDsBatchMeta *)nvds_batch_meta_copy_func(batch, NULL);
    nvds_destroy_batch_meta(batch);
    NvDsFrameMeta *copied_frame =
        copy && copy->frame_meta_list ? (NvDsFrameMeta *)copy->frame_meta_list->data : NULL;
    NvDsUserMeta *um = copied_frame && copied_frame->frame_user_meta_list
                           ? (NvDsUserMeta *)copied_frame->frame_user_meta_list->data
                           : NULL;
    NvDsInferSegmentationMeta *seg = um ? (NvDsInferSegmentationMeta *)um->user_meta_data : NULL;
    CHECK(seg && seg->classes == 2 && seg->width == 3 && seg->height == 2,
          "copied NHWC segmentation dimensions survive source release");
    const int expected[] = {0, 1, -1, 0, 1, -1};
    for (int i = 0; i < 6; i++)
        CHECK(seg && seg->class_map[i] == expected[i], "thresholded NHWC class map");
    CHECK(seg && seg->class_probabilities_map[0] == .9f && seg->class_probabilities_map[1] == .1f &&
              seg->class_probabilities_map[6] == .1f && seg->class_probabilities_map[7] == .8f,
          "probability metadata follows public class-major layout");
    if (copy)
        nvds_destroy_batch_meta(copy);
}

/* A rejected parser config must stop the element itself, including when a
 * previously valid property value is replaced. EOS would hide the mistake. */
static void test_invalid_segmentation_element_config(void)
{
    const char *invalid[] = {"config_segmentation_bad_order.yml",
                             "config_segmentation_bad_threshold.yml",
                             "config_segmentation_bad_order.yml"};
    for (size_t i = 0; i < G_N_ELEMENTS(invalid); i++) {
        GError *error = NULL;
        GstElement *pipe = gst_parse_launch(
            "videotestsrc num-buffers=1 ! video/x-raw,format=NV12,width=64,height=64 ! "
            "nvdspostprocess name=post ! fakesink sync=false",
            &error);
        CHECK(pipe != NULL && error == NULL, "invalid-config pipeline parses");
        g_clear_error(&error);
        if (!pipe)
            continue;
        GstElement *post = gst_bin_get_by_name(GST_BIN(pipe), "post");
        char path[512];
        if (i == 2) {
            snprintf(path, sizeof path, "%s/config_segmentation_nhwc.yml", POSTPROCESS_FIXTURE_DIR);
            g_object_set(post, "postprocesslib-config-file", path, NULL);
        }
        snprintf(path, sizeof path, "%s/%s", POSTPROCESS_FIXTURE_DIR, invalid[i]);
        g_object_set(post, "postprocesslib-config-file", path, NULL);
        GstBus *bus = gst_element_get_bus(pipe);
        gst_element_set_state(pipe, GST_STATE_PLAYING);
        GstMessage *msg = gst_bus_timed_pop_filtered(
            bus, 5 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR,
              "invalid segmentation config raises a GStreamer error before EOS");
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *received = NULL;
            gst_message_parse_error(msg, &received, NULL);
            CHECK(received && received->domain == GST_RESOURCE_ERROR &&
                      received->code == GST_RESOURCE_ERROR_SETTINGS,
                  "invalid segmentation config reports resource settings error");
            g_clear_error(&received);
        }
        if (msg)
            gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        if (i == 2) {
            snprintf(path, sizeof path, "%s/config_segmentation_nhwc.yml", POSTPROCESS_FIXTURE_DIR);
            g_object_set(post, "postprocesslib-config-file", path, NULL);
            wait_eos(pipe, "valid config restart EOS", 5 * GST_SECOND);
        }
        gst_object_unref(bus);
        gst_object_unref(post);
        gst_object_unref(pipe);
    }
}

static void test_resnet_letterbox_roi(void)
{
    NvDsPostprocessCfg cfg;
    char path[512];
    snprintf(path, sizeof path, "%s/config_resnet.yml", POSTPROCESS_FIXTURE_DIR);
    CHECK(nvdspostprocess_cfg_parse(&cfg, path), "letterbox detector config parses");
    NvDsFrameMeta *frame = NULL;
    NvDsBatchMeta *batch = make_batch(&frame);
    frame->source_frame_width = 200;
    frame->source_frame_height = 100;
    NvDsObjectMeta *parent = nvds_acquire_obj_meta_from_pool(batch);
    parent->rect_params.left = 30;
    parent->rect_params.top = 10;
    parent->rect_params.width = 128;
    parent->rect_params.height = 64;
    nvds_add_obj_meta_to_frame(frame, parent, NULL);
    float coverage[] = {.9f};
    float boxes[] = {(.5f - 40.f) / 35.f, (.5f - 20.f) / 35.f, (70.f - .5f) / 35.f,
                     (50.f - .5f) / 35.f};
    NvDsInferLayerInfo layers[2] = {};
    layers[0].layerName = "output_cov/Sigmoid";
    layers[0].dataType = FLOAT;
    layers[0].buffer = coverage;
    layers[0].inferDims.numDims = 3;
    layers[0].inferDims.d[0] = layers[0].inferDims.d[1] = layers[0].inferDims.d[2] = 1;
    layers[0].inferDims.numElements = 1;
    layers[1].layerName = "output_bbox/BiasAdd";
    layers[1].dataType = FLOAT;
    layers[1].buffer = boxes;
    layers[1].inferDims.numDims = 3;
    layers[1].inferDims.d[0] = 4;
    layers[1].inferDims.d[1] = layers[1].inferDims.d[2] = 1;
    layers[1].inferDims.numElements = 4;
    NvDsInferTensorMeta tensor = {};
    tensor.unique_id = 10;
    tensor.num_output_layers = 2;
    tensor.output_layers_info = layers;
    tensor.network_info.width = 64;
    tensor.network_info.height = 64;
    tensor.maintain_aspect_ratio = TRUE;
    tensor.symmetric_padding = TRUE;
    CHECK(nvdspostprocess_parse_tensor_for_object(batch, frame, parent, &tensor, &cfg) == 1,
          "letterboxed ROI detector parsed");
    NvDsObjectMeta *child = NULL;
    for (GList *l = frame->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *obj = (NvDsObjectMeta *)l->data;
        if (obj != parent)
            child = obj;
    }
    CHECK(child && child->parent == parent, "detector retains ROI parent");
    CHECK(child && fabsf(child->rect_params.left - 110.f) < .1f &&
              fabsf(child->rect_params.top - 18.f) < .1f &&
              fabsf(child->rect_params.width - 48.f) < .1f &&
              fabsf(child->rect_params.height - 56.f) < .1f,
          "inverse letterbox removes padding and clips to parent ROI");
    nvds_destroy_batch_meta(batch);
}

static void pair_tensor_free(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    NvDsInferTensorMeta *tensor = (NvDsInferTensorMeta *)um->user_meta_data;
    if (!tensor)
        return;
    for (guint i = 0; i < tensor->num_output_layers; i++) {
        g_free((gpointer)tensor->output_layers_info[i].layerName);
        g_free(tensor->output_layers_info[i].buffer);
    }
    g_free(tensor->output_layers_info);
    g_free(tensor);
    um->user_meta_data = NULL;
}

static void roi_meta_free(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    NvDsRoiMeta *roi = (NvDsRoiMeta *)um->user_meta_data;
    if (!roi)
        return;
    while (roi->roi_user_meta_list) {
        NvDsUserMeta *nested = (NvDsUserMeta *)roi->roi_user_meta_list->data;
        if (nested->base_meta.batch_meta)
            nvds_remove_user_meta_from_roi(roi, nested);
        else {
            roi->roi_user_meta_list =
                g_list_delete_link(roi->roi_user_meta_list, roi->roi_user_meta_list);
            pair_tensor_free(nested, NULL);
            g_free(nested);
        }
    }
    g_free(roi);
    um->user_meta_data = NULL;
}

static gpointer roi_meta_copy(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsRoiMeta *src = (NvDsRoiMeta *)((NvDsUserMeta *)data)->user_meta_data;
    NvDsRoiMeta *dst = (NvDsRoiMeta *)g_memdup2(src, sizeof *src);
    dst->roi_user_meta_list = NULL;
    for (GList *l = src->roi_user_meta_list; l; l = l->next) {
        NvDsUserMeta *old_um = (NvDsUserMeta *)l->data;
        NvDsInferTensorMeta *old_tm = (NvDsInferTensorMeta *)old_um->user_meta_data;
        NvDsInferTensorMeta *tm = (NvDsInferTensorMeta *)g_memdup2(old_tm, sizeof *tm);
        tm->output_layers_info = g_new0(NvDsInferLayerInfo, tm->num_output_layers);
        for (guint i = 0; i < tm->num_output_layers; i++) {
            tm->output_layers_info[i] = old_tm->output_layers_info[i];
            tm->output_layers_info[i].layerName = g_strdup(old_tm->output_layers_info[i].layerName);
            gsize bytes = old_tm->output_layers_info[i].inferDims.numElements * sizeof(float);
            tm->output_layers_info[i].buffer =
                g_memdup2(old_tm->output_layers_info[i].buffer, bytes);
        }
        NvDsUserMeta *nested = g_new0(NvDsUserMeta, 1);
        nested->base_meta.meta_type = (NvDsMetaType)NVDSINFER_TENSOR_OUTPUT_META;
        nested->user_meta_data = tm;
        dst->roi_user_meta_list = g_list_append(dst->roi_user_meta_list, nested);
    }
    return dst;
}

static GstPadProbeReturn attach_preprocessor_roi(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    gboolean copied = GPOINTER_TO_INT(user);
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf || gst_buffer_get_nvds_batch_meta(buf))
        return GST_PAD_PROBE_OK;
    NvDsBatchMeta *batch = nvds_create_batch_meta(copied ? 2 : 1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_id = 0;
    frame->source_frame_width = 200;
    frame->source_frame_height = 100;
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsRoiMeta *roi = g_new0(NvDsRoiMeta, 1);
    roi->frame_meta = frame;
    roi->roi.left = 30;
    roi->roi.top = 10;
    roi->roi.width = 128;
    roi->roi.height = 64;
    roi->scale_ratio_x = .5;
    roi->scale_ratio_y = .5;
    roi->offset_top = 16;
    NvDsInferTensorMeta *tensor = g_new0(NvDsInferTensorMeta, 1);
    tensor->unique_id = 10;
    tensor->num_output_layers = 2;
    tensor->output_layers_info = g_new0(NvDsInferLayerInfo, 2);
    tensor->network_info.width = tensor->network_info.height = 64;
    tensor->maintain_aspect_ratio = TRUE;
    tensor->symmetric_padding = TRUE;
    NvDsInferLayerInfo *cov = &tensor->output_layers_info[0];
    cov->layerName = g_strdup("output_cov/Sigmoid");
    cov->dataType = FLOAT;
    cov->buffer = g_new(float, 1);
    ((float *)cov->buffer)[0] = .9f;
    cov->inferDims.numDims = 3;
    cov->inferDims.d[0] = cov->inferDims.d[1] = cov->inferDims.d[2] = 1;
    cov->inferDims.numElements = 1;
    NvDsInferLayerInfo *boxes = &tensor->output_layers_info[1];
    boxes->layerName = g_strdup("output_bbox/BiasAdd");
    boxes->dataType = FLOAT;
    boxes->buffer = g_new(float, 4);
    float values[] = {(.5f - 40.f) / 35.f, (.5f - 20.f) / 35.f, (70.f - .5f) / 35.f,
                      (50.f - .5f) / 35.f};
    memcpy(boxes->buffer, values, sizeof values);
    boxes->inferDims.numDims = 3;
    boxes->inferDims.d[0] = 4;
    boxes->inferDims.d[1] = boxes->inferDims.d[2] = 1;
    boxes->inferDims.numElements = 4;
    NvDsUserMeta *tum = nvds_acquire_user_meta_from_pool(batch);
    tum->user_meta_data = tensor;
    tum->base_meta.meta_type = (NvDsMetaType)NVDSINFER_TENSOR_OUTPUT_META;
    tum->base_meta.release_func = pair_tensor_free;
    nvds_add_user_meta_to_roi(roi, tum);
    NvDsUserMeta *rum = nvds_acquire_user_meta_from_pool(batch);
    rum->user_meta_data = roi;
    rum->base_meta.meta_type = (NvDsMetaType)NVDS_ROI_META;
    rum->base_meta.copy_func = roi_meta_copy;
    rum->base_meta.release_func = roi_meta_free;
    nvds_add_user_meta_to_frame(frame, rum);
    if (copied) {
        NvDsFrameMeta *second = nvds_acquire_frame_meta_from_pool(batch);
        second->source_id = 1;
        second->source_frame_width = 200;
        second->source_frame_height = 100;
        nvds_add_frame_meta_to_batch(batch, second);
        NvDsObjectMeta *lookalike = nvds_acquire_obj_meta_from_pool(batch);
        lookalike->object_id = 43;
        lookalike->rect_params.left = 180;
        lookalike->rect_params.top = 10;
        lookalike->rect_params.width = 20;
        lookalike->rect_params.height = 20;
        nvds_add_obj_meta_to_frame(second, lookalike, NULL);
        for (int i = 0; i < 2; i++) {
            NvDsObjectMeta *parent = nvds_acquire_obj_meta_from_pool(batch);
            parent->object_id = i ? 44 : 42;
            parent->rect_params.left = 180;
            parent->rect_params.top = 10;
            parent->rect_params.width = 40; /* clipped at the frame boundary */
            parent->rect_params.height = 20;
            nvds_add_obj_meta_to_frame(second, parent, NULL);
            NvDsRoiMeta *object_roi = (NvDsRoiMeta *)roi_meta_copy(rum, NULL);
            object_roi->frame_meta = second;
            object_roi->object_meta = parent;
            object_roi->roi.left = 180;
            object_roi->roi.top = 10;
            object_roi->roi.width = 20;
            object_roi->roi.height = 20;
            object_roi->scale_ratio_x = object_roi->scale_ratio_y = 3.2;
            object_roi->offset_top = 0;
            NvDsUserMeta *inner = (NvDsUserMeta *)object_roi->roi_user_meta_list->data;
            NvDsInferTensorMeta *tm = (NvDsInferTensorMeta *)inner->user_meta_data;
            float *box = (float *)tm->output_layers_info[1].buffer;
            box[0] = box[1] = .5f / 35.f;
            box[2] = box[3] = (31.f - .5f) / 35.f;
            NvDsUserMeta *object_um = nvds_acquire_user_meta_from_pool(batch);
            object_um->user_meta_data = object_roi;
            object_um->base_meta.meta_type = (NvDsMetaType)NVDS_ROI_META;
            object_um->base_meta.copy_func = roi_meta_copy;
            object_um->base_meta.release_func = roi_meta_free;
            nvds_add_user_meta_to_obj(parent, object_um);
            if (i == 0) {
                /* A frame-owned copy has a stale object pointer. Its clipped
                 * crop is identical to the different lookalike object. */
                NvDsUserMeta *ambiguous = nvds_acquire_user_meta_from_pool(batch);
                ambiguous->user_meta_data = roi_meta_copy(object_um, NULL);
                ambiguous->base_meta.meta_type = (NvDsMetaType)NVDS_ROI_META;
                ambiguous->base_meta.copy_func = roi_meta_copy;
                ambiguous->base_meta.release_func = roi_meta_free;
                nvds_add_user_meta_to_frame(second, ambiguous);
            }
        }
        NvDsBatchMeta *copy = (NvDsBatchMeta *)nvds_batch_meta_copy_func(batch, NULL);
        nvds_destroy_batch_meta(batch);
        batch = copy;
    }
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    if (meta)
        meta->meta_type = NVDS_BATCH_GST_META;
    return GST_PAD_PROBE_OK;
}

typedef struct {
    int objects, box_ok, parent_ok;
} RoiAcc;

static GstPadProbeReturn inspect_preprocessor_roi(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    RoiAcc *acc = (RoiAcc *)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    if (!batch || !batch->frame_meta_list)
        return GST_PAD_PROBE_OK;
    for (GList *f = batch->frame_meta_list; f; f = f->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)f->data;
        for (GList *l = frame->obj_meta_list; l; l = l->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)l->data;
            acc->objects++;
            gboolean box_ok = frame->source_id == 0
                                  ? fabsf(obj->rect_params.left - 110.f) < .1f &&
                                        fabsf(obj->rect_params.top - 18.f) < .1f &&
                                        fabsf(obj->rect_params.width - 48.f) < .1f &&
                                        fabsf(obj->rect_params.height - 56.f) < .1f
                                  : fabsf(obj->rect_params.left - 180.f) < .1f &&
                                        fabsf(obj->rect_params.top - 10.f) < .1f &&
                                        fabsf(obj->rect_params.width - 10.f) < .1f &&
                                        fabsf(obj->rect_params.height - 10.f) < .1f;
            if (box_ok) {
                acc->box_ok++;
                if (frame->source_id == 1 && obj->parent &&
                    (obj->parent->object_id == 42 || obj->parent->object_id == 44))
                    acc->parent_ok++;
            }
        }
    }
    return GST_PAD_PROBE_OK;
}

static void test_preprocessor_roi_pipeline(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/config_resnet.yml", POSTPROCESS_FIXTURE_DIR);
    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=1 ! video/x-raw,format=NV12,width=64,height=64 ! "
             "nvdspostprocess name=post preprocessor-support=true "
             "postprocesslib-config-file=%s ! fakesink sync=false",
             path);
    GError *error = NULL;
    GstElement *pipe = gst_parse_launch(launch, &error);
    CHECK(pipe != NULL, "preprocessor ROI pipeline parses");
    g_clear_error(&error);
    if (!pipe)
        return;
    GstElement *post = gst_bin_get_by_name(GST_BIN(pipe), "post");
    GstPad *sink = gst_element_get_static_pad(post, "sink");
    GstPad *src = gst_element_get_static_pad(post, "src");
    RoiAcc acc = {};
    gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, attach_preprocessor_roi, NULL, NULL);
    gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, inspect_preprocessor_roi, &acc, NULL);
    wait_eos(pipe, "preprocessor ROI EOS", 15 * GST_SECOND);
    CHECK(acc.objects == 1 && acc.box_ok == 1,
          "nested ROI tensor inverse maps and clips on its source frame");
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(post);
    gst_object_unref(pipe);
}

static void test_copied_preprocessor_roi_pipeline(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/config_resnet.yml", POSTPROCESS_FIXTURE_DIR);
    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=1 ! video/x-raw,format=NV12,width=64,height=64 ! "
             "nvdspostprocess name=post preprocessor-support=true "
             "postprocesslib-config-file=%s ! fakesink sync=false",
             path);
    GError *error = NULL;
    GstElement *pipe = gst_parse_launch(launch, &error);
    CHECK(pipe != NULL && error == NULL, "copied ROI pipeline parses");
    g_clear_error(&error);
    if (!pipe)
        return;
    GstElement *post = gst_bin_get_by_name(GST_BIN(pipe), "post");
    GstPad *sink = gst_element_get_static_pad(post, "sink");
    GstPad *src = gst_element_get_static_pad(post, "src");
    RoiAcc acc = {};
    gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, attach_preprocessor_roi, GINT_TO_POINTER(1),
                      NULL);
    gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, inspect_preprocessor_roi, &acc, NULL);
    wait_eos(pipe, "copied ROI EOS", 15 * GST_SECOND);
    CHECK(acc.objects == 6 && acc.box_ok == 3 && acc.parent_ok == 2,
          "copied object-owned ROIs retain parents despite clipping and duplicate rectangles");
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(post);
    gst_object_unref(pipe);
}

/* The tensor-meta contract permits device-only outputs. Exercise a real HIP
 * allocation and H2D copy; a host parser must retrieve it before decoding. */
static void test_hip_device_tensor_contract(void)
{
    void *hip = dlopen("libamdhip64.so", RTLD_NOW | RTLD_LOCAL);
    if (!hip) {
        printf("SKIP nvdspostprocess HIP device tensor: HIP runtime unavailable\n");
        return;
    }
    auto get_count = (int (*)(int *))dlsym(hip, "hipGetDeviceCount");
    auto allocate = (int (*)(void **, size_t))dlsym(hip, "hipMalloc");
    auto copy = (int (*)(void *, const void *, size_t, int))dlsym(hip, "hipMemcpy");
    auto release = (int (*)(void *))dlsym(hip, "hipFree");
    auto device_name = (int (*)(char *, int, int))dlsym(hip, "hipDeviceGetName");
    auto set_device = (int (*)(int))dlsym(hip, "hipSetDevice");
    int devices = 0;
    if (!get_count || !allocate || !copy || !release || get_count(&devices) != 0 || devices < 1) {
        printf("SKIP nvdspostprocess HIP device tensor: no HIP device\n");
        dlclose(hip);
        return;
    }
    int selected = 0;
    char name[256] = "unknown";
    if (device_name) {
        for (int i = 0; i < devices; i++) {
            char candidate[256] = "unknown";
            if (device_name(candidate, sizeof candidate, i) == 0 && strstr(candidate, "7900 XT")) {
                selected = i;
                break;
            }
        }
        device_name(name, sizeof name, selected);
    }
    if (set_device)
        CHECK(set_device(selected) == 0, "select HIP device");
    NvDsPostprocessCfg cfg;
    char path[512];
    snprintf(path, sizeof path, "%s/config_parity.yml", POSTPROCESS_FIXTURE_DIR);
    CHECK(nvdspostprocess_cfg_parse(&cfg, path), "HIP detector config parses");
    float det[] = {4, 5, 10, 11, .9f, 0};
    void *dev = NULL;
    CHECK(allocate(&dev, sizeof det) == 0 && dev, "HIP tensor allocated");
    if (dev) {
        CHECK(copy(dev, det, sizeof det, 1) == 0, "HIP H2D tensor copy");
        NvDsFrameMeta *frame = NULL;
        NvDsBatchMeta *batch = make_batch(&frame);
        NvDsInferTensorMeta tensor = make_tensor(7, "output", NULL, 6);
        tensor.output_layers_info[0].inferDims.numDims = 2;
        tensor.output_layers_info[0].inferDims.d[0] = 1;
        tensor.output_layers_info[0].inferDims.d[1] = 6;
        void *dev_ptrs[] = {dev};
        tensor.out_buf_ptrs_dev = dev_ptrs;
        tensor.gpu_id = selected;
        CHECK(nvdspostprocess_parse_tensor(batch, frame, &tensor, &cfg) == 1,
              "HIP device-only output decoded");
        CHECK(g_list_length(frame->obj_meta_list) == 1, "HIP output object meta");
        nvds_destroy_batch_meta(batch);
        release(dev);
        printf("nvdspostprocess HIP device tensor: PASS (%s, device %d of %d)\n", name, selected,
               devices);
    }
    dlclose(hip);
}

static void test_config_and_tensor_type_contracts(void)
{
    NvDsPostprocessCfg cfg;
    CHECK(!nvdspostprocess_cfg_parse(NULL, "x.yml"), "NULL cfg rejected");
    CHECK(!nvdspostprocess_cfg_parse(&cfg, NULL), "NULL path rejected");
    CHECK(!nvdspostprocess_cfg_parse(&cfg, ""), "empty path rejected");
    CHECK(!nvdspostprocess_cfg_parse(&cfg, "/tmp/no-such-nvdspostprocess-cfg.txt"),
          "missing INI rejected");

    gchar *tmpdir = g_dir_make_tmp("postproc-cfg-XXXXXX", NULL);
    CHECK(tmpdir != NULL, "tmp dir for cfg tests");
    if (!tmpdir)
        return;

    /* INI config with labelfile-path, [class-attrs-all], and per-class [class-attrs-0]. */
    gchar *lbl = g_build_filename(tmpdir, "labels.txt", NULL);
    gchar *ini = g_build_filename(tmpdir, "det.txt", NULL);
    gchar *yml = g_build_filename(tmpdir, "det.yml", NULL);
    g_file_set_contents(lbl, "car\n\nperson;pedestrian\n", -1, NULL);
    g_file_set_contents(ini,
                        "[property]\n"
                        "network-type=0\n"
                        "cluster-mode=2\n"
                        "labelfile-path=labels.txt\n"
                        "[class-attrs-all]\n"
                        "pre-cluster-threshold=0.2\n"
                        "nms-iou-threshold=0.45\n"
                        "topk=10\n"
                        "eps=0.3\n"
                        "minBoxes=1\n"
                        "dbscan-min-score=0.1\n"
                        "[class-attrs-0]\n"
                        "pre-cluster-threshold=0.25\n"
                        "nms-iou-threshold=0.4\n"
                        "topk=5\n"
                        "eps=0.25\n"
                        "minBoxes=1\n"
                        "dbscan-min-score=0.15\n"
                        "num-detected-classes=2\n",
                        -1, NULL);
    CHECK(nvdspostprocess_cfg_parse(&cfg, ini), "INI with per-class attrs + labels parses");
    CHECK(cfg.labels.size() == 2 && cfg.labels[0] == "car" && cfg.class_attrs.count(0) == 1 &&
              cfg.class_attrs[0].has_nms_iou && cfg.class_attrs[0].has_topk &&
              cfg.class_attrs[0].has_eps && cfg.class_attrs[0].has_min_boxes &&
              cfg.class_attrs[0].has_dbscan_score,
          "INI populated all per-class attributes and labels");

    /* YAML with quoted string values, inline comments, and stray lines without colons. */
    g_file_set_contents(yml,
                        "property:\n"
                        "  network-type: 0 # detector\n"
                        "  labelfile-path: \"labels.txt\"\n"
                        "  strayline\n",
                        -1, NULL);
    NvDsPostprocessCfg ycfg;
    CHECK(nvdspostprocess_cfg_parse(&ycfg, yml), "YAML with quotes and inline comments parses");
    CHECK(ycfg.labels.size() == 2, "YAML quoted labelfile-path loaded");

    /* Detector layouts: 1D [6], 3D [1, 1, 6], and transposed 3D [1, 6, 2] using per-class attrs. */
    {
        NvDsFrameMeta *frame = NULL;
        NvDsBatchMeta *batch = make_batch(&frame);
        float det1d[6] = {10, 10, 20, 20, 0.9f, 0};
        NvDsInferTensorMeta t = make_tensor(1, "output", det1d, 6);
        t.output_layers_info[0].inferDims.numDims = 1;
        t.output_layers_info[0].inferDims.d[0] = 6;
        CHECK(nvdspostprocess_parse_tensor(batch, frame, &t, &cfg) == 1, "1D [6] detector parsed");
        nvds_destroy_batch_meta(batch);
    }
    {
        NvDsFrameMeta *frame = NULL;
        NvDsBatchMeta *batch = make_batch(&frame);
        float det3d[6] = {12, 14, 24, 24, 0.85f, 0};
        NvDsInferTensorMeta t = make_tensor(1, "output", det3d, 6);
        t.output_layers_info[0].inferDims.numDims = 3;
        t.output_layers_info[0].inferDims.d[0] = 1;
        t.output_layers_info[0].inferDims.d[1] = 1;
        t.output_layers_info[0].inferDims.d[2] = 6;
        CHECK(nvdspostprocess_parse_tensor(batch, frame, &t, &cfg) == 1,
              "3D [1,1,6] detector parsed");
        nvds_destroy_batch_meta(batch);
    }
    {
        NvDsFrameMeta *frame = NULL;
        NvDsBatchMeta *batch = make_batch(&frame);
        /* Transposed [1, 6, 2]: row c has values for detections 0 and 1. */
        float detT[12] = {10, 50, 10, 50, 20, 20, 20, 20, 0.9f, 0.8f, 0, 1};
        NvDsInferTensorMeta t = make_tensor(1, "output", detT, 12);
        t.output_layers_info[0].inferDims.numDims = 3;
        t.output_layers_info[0].inferDims.d[0] = 1;
        t.output_layers_info[0].inferDims.d[1] = 6;
        t.output_layers_info[0].inferDims.d[2] = 2;
        CHECK(nvdspostprocess_parse_tensor(batch, frame, &t, &cfg) == 2,
              "transposed 3D [1,6,2] detector parsed");
        nvds_destroy_batch_meta(batch);
    }

    /* Non-float tensor conversions: INT8, UINT8, INT32, INT64, and HALF subnormal/Inf/NaN. */
    NvDsPostprocessCfg cls_cfg;
    cls_cfg.network_type = 1;
    cls_cfg.classifier_threshold = 0.5f;
    cls_cfg.labels = {"zero", "one"};
    {
        int8_t d8[2] = {0, 1};
        uint8_t du8[2] = {0, 2};
        int32_t d32[2] = {0, 3};
        int64_t d64[2] = {0, 4};
        uint16_t d16[3] = {0x0001u /* subnormal */, 0x7c00u /* +inf */, 0x7e00u /* NaN */};
        const struct {
            NvDsInferDataType dt;
            void *buf;
            guint n;
        } types[] = {
            {INT8, d8, 2}, {UINT8, du8, 2}, {INT32, d32, 2}, {INT64, d64, 2}, {HALF, d16, 3},
        };
        for (size_t i = 0; i < G_N_ELEMENTS(types); i++) {
            NvDsFrameMeta *frame = NULL;
            NvDsBatchMeta *batch = make_batch(&frame);
            NvDsInferTensorMeta t = make_tensor(1, "probs", NULL, types[i].n);
            t.output_layers_info[0].dataType = types[i].dt;
            t.output_layers_info[0].buffer = types[i].buf;
            t.output_layers_info[0].inferDims.numDims = 1;
            t.output_layers_info[0].inferDims.d[0] = types[i].n;
            CHECK(nvdspostprocess_parse_tensor(batch, frame, &t, &cls_cfg) >= 0,
                  "non-float classifier tensor decoded cleanly");
            nvds_destroy_batch_meta(batch);
        }
    }

    g_remove(lbl);
    g_remove(ini);
    g_remove(yml);
    g_rmdir(tmpdir);
    g_free(lbl);
    g_free(ini);
    g_free(yml);
    g_free(tmpdir);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdspostprocess_register(NULL), "register");
    test_factory_name();
    test_md_property_names_present();
    test_property_defaults();
    test_property_roundtrip();
    test_config_yaml();
    test_config_ini_unknown_continues();
    test_dummy_eos();
    test_dummy_tensor_object();
    test_detector_contract();
    test_classifier_contract();
    test_segmentation_contract();
    test_fp16_classifier_and_batched_segmentation();
    test_resnet_pair_contract();
    test_fullframe_classifier_pipeline();
    test_multi_output_classifier();
    test_nhwc_segmentation_threshold_and_copy();
    test_invalid_segmentation_element_config();
    test_resnet_letterbox_roi();
    test_preprocessor_roi_pipeline();
    test_copied_preprocessor_roi_pipeline();
    test_hip_device_tensor_contract();
    test_config_and_tensor_type_contracts();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdspostprocess: all checks passed\n");
    return 0;
}
