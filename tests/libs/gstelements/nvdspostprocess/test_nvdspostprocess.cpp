/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdspostprocess (packet nvds-pre-postprocess / #191).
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
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#ifdef __clang__
#pragma GCC diagnostic ignored "-Wnon-c-typedef-for-linkage"
#endif
#include "gstnvdsinfer.h"
#pragma GCC diagnostic pop
#include "gstnvdsmeta.h"
#include "gstnvdspostprocess.h"
#include "nvdsmeta.h"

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
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdspostprocess: all checks passed\n");
    return 0;
}
