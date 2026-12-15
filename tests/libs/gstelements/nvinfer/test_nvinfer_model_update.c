/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for Gst-nvinfer on-the-fly model update:
 *   - DeepStream 9.1 docs (DS_on_the_fly_model.html)
 *   - Upstream src/gst-plugins/gst-nvinfer/gstnvinfer.cpp & gstnvinfer_impl.cpp:
 *       * "model-engine-file" property is GST_PARAM_MUTABLE_PLAYING
 *       * "model-updated" signal signature: void(GstElement *, gint err, gchar *path)
 *       * Updating model-engine-file while running swaps the active inference
 *         engine without stopping the pipeline and emits "model-updated" with
 *         err == 0 on success or err != 0 on failure while preserving the last
 *         working engine.
 */
#include <glib/gstdio.h>
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gstnvdsmeta.h"
#include "gstnvinfer.h"
#include "nvdsmeta.h"
#include "nvinfer_mock_mgx.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    int count;
    gint last_err;
    gchar last_path[512];
} UpdateCapture;

static void on_model_updated(GstElement *elem, gint err, const gchar *path, gpointer ud)
{
    (void)elem;
    UpdateCapture *cap = (UpdateCapture *)ud;
    cap->count++;
    cap->last_err = err;
    g_strlcpy(cap->last_path, path ? path : "", sizeof cap->last_path);
}

static GstBuffer *make_rgba_buffer(gint w, gint h, guint64 pts_ns)
{
    gsize size = (gsize)w * (gsize)h * 4;
    GstBuffer *buf = gst_buffer_new_allocate(NULL, size, NULL);
    GstMapInfo map;
    gst_buffer_map(buf, &map, GST_MAP_WRITE);
    memset(map.data, 0x40, map.size);
    gst_buffer_unmap(buf, &map);
    GST_BUFFER_PTS(buf) = pts_ns;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static void setup_detect_output(MockOutput *dst, int target_class)
{
    /* YOLO-style detector output [1, 1, 6]: (cx, cy, w, h, score0, score1). */
    static const int64_t shape[3] = {1, 1, 6};
    float row[6] = {32.0f, 32.0f, 20.0f, 20.0f, 0.0f, 0.0f};
    row[4 + target_class] = 0.9f;
    mock_output_to(&dst[0], "boxes", shape, 3, row, sizeof row, NV_PROV_FLOAT);
}

static int push_and_first_class(GstElement *appsrc, GstElement *appsink, guint64 idx)
{
    GstBuffer *buf = make_rgba_buffer(64, 64, idx * (GST_SECOND / 30));
    GstFlowReturn ret = gst_app_src_push_buffer(GST_APP_SRC(appsrc), buf);
    CHECK(ret == GST_FLOW_OK, "appsrc push ok");
    GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(appsink), 5 * GST_SECOND);
    CHECK(sample != NULL, "appsink pulled sample");
    if (!sample)
        return -1;
    GstBuffer *out = gst_sample_get_buffer(sample);
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(out);
    int cls = -1;
    if (batch && batch->frame_meta_list && batch->frame_meta_list->data) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)batch->frame_meta_list->data;
        if (fm->obj_meta_list && fm->obj_meta_list->data) {
            NvDsObjectMeta *om = (NvDsObjectMeta *)fm->obj_meta_list->data;
            cls = om->class_id;
        }
    }
    gst_sample_unref(sample);
    return cls;
}

static void test_signal_and_property_contract(void)
{
    GstElement *infer = gst_element_factory_make("nvinfer", NULL);
    CHECK(infer != NULL, "nvinfer factory creates element");
    if (!infer)
        return;

    GParamSpec *pspec =
        g_object_class_find_property(G_OBJECT_GET_CLASS(infer), "model-engine-file");
    CHECK(pspec != NULL, "model-engine-file property exists");
    if (pspec) {
        CHECK((pspec->flags & GST_PARAM_MUTABLE_PLAYING) != 0,
              "model-engine-file has GST_PARAM_MUTABLE_PLAYING");
    }

    guint sig_id = g_signal_lookup("model-updated", G_OBJECT_TYPE(infer));
    CHECK(sig_id != 0, "model-updated signal is registered on nvinfer");
    if (sig_id) {
        GSignalQuery q;
        g_signal_query(sig_id, &q);
        CHECK(q.return_type == G_TYPE_NONE, "model-updated returns G_TYPE_NONE");
        CHECK(q.n_params == 2, "model-updated takes 2 parameters");
        if (q.n_params == 2) {
            CHECK(q.param_types[0] == G_TYPE_INT, "model-updated param 0 is G_TYPE_INT");
            CHECK(q.param_types[1] == G_TYPE_STRING, "model-updated param 1 is G_TYPE_STRING");
        }
    }
    gst_object_unref(infer);
}

static void test_live_model_update_pipeline(void)
{
    gchar *dir = g_dir_make_tmp("nvinfer-ota-XXXXXX", NULL);
    CHECK(dir != NULL, "temp dir created");
    if (!dir)
        return;

    gchar *model_a = g_build_filename(dir, "model_a.onnx", NULL);
    gchar *model_b = g_build_filename(dir, "model_b.onnx", NULL);
    gchar *model_c = g_build_filename(dir, "model_c.mxr", NULL);
    gchar *bad_engine = g_build_filename(dir, "tensorrt.engine", NULL);
    gchar *missing_onnx = g_build_filename(dir, "does_not_exist.onnx", NULL);
    gchar *cfg_path = g_build_filename(dir, "nvinfer.txt", NULL);

    CHECK(g_file_set_contents(model_a, "mock-a", -1, NULL), "write model_a");
    CHECK(g_file_set_contents(model_b, "mock-b", -1, NULL), "write model_b");
    CHECK(g_file_set_contents(model_c, "mock-c", -1, NULL), "write model_c");
    CHECK(g_file_set_contents(bad_engine, "trt-bin", -1, NULL), "write bad_engine");

    gchar *cfg_body = g_strdup_printf("[property]\n"
                                      "onnx-file=%s\n"
                                      "batch-size=1\n"
                                      "network-type=0\n"
                                      "num-detected-classes=2\n"
                                      "cluster-mode=4\n"
                                      "infer-dims=3;64;64\n"
                                      "[class-attrs-all]\n"
                                      "pre-cluster-threshold=0.5\n",
                                      model_a);
    CHECK(g_file_set_contents(cfg_path, cfg_body, -1, NULL), "write nvinfer config");
    g_free(cfg_body);

    mock_reset();
    setup_detect_output(g_mock.outs, 0);
    g_mock.n_outs = 1;
    g_mock.model2 = model_b;
    setup_detect_output(g_mock.outs2, 1);
    g_mock.n_outs2 = 1;

    GstElement *pipe = gst_pipeline_new("ota-pipe");
    GstElement *src = gst_element_factory_make("appsrc", "src");
    GstElement *infer = gst_element_factory_make("nvinfer", "infer");
    GstElement *sink = gst_element_factory_make("appsink", "sink");
    CHECK(pipe && src && infer && sink, "pipeline elements created");

    UpdateCapture cap;
    memset(&cap, 0, sizeof cap);
    g_signal_connect(infer, "model-updated", G_CALLBACK(on_model_updated), &cap);

    /* Pre-start (NULL state): setting model-engine-file stores it without emitting. */
    g_object_set(infer, "model-engine-file", model_a, NULL);
    CHECK(cap.count == 0, "NULL-state model-engine-file does not emit model-updated");
    g_object_set(infer, "config-file-path", cfg_path, NULL);

    GstCaps *caps =
        gst_caps_from_string("video/x-raw,format=RGBA,width=64,height=64,framerate=30/1");
    g_object_set(src, "caps", caps, "format", GST_FORMAT_TIME, NULL);
    gst_caps_unref(caps);
    g_object_set(sink, "sync", FALSE, NULL);

    gst_bin_add_many(GST_BIN(pipe), src, infer, sink, NULL);
    CHECK(gst_element_link_many(src, infer, sink, NULL), "pipeline linked");

    /* Swap in READY state emits model-updated with err == 0. */
    CHECK(gst_element_set_state(pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "pipeline READY");
    g_object_set(infer, "model-engine-file", model_a, NULL);
    CHECK(cap.count == 1 && cap.last_err == 0 && strcmp(cap.last_path, model_a) == 0,
          "READY-state model update emits err=0");

    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "pipeline PLAYING");

    /* Frame 1 runs model A -> class 0. */
    int cls1 = push_and_first_class(src, sink, 0);
    CHECK(cls1 == 0, "before swap: model A predicts class 0");
    CHECK(g_mock.runs == 1 && g_mock.runs2 == 0, "before swap: mock ran model A");

    /* Live hot-swap to model B while PLAYING. */
    g_object_set(infer, "model-engine-file", model_b, NULL);
    CHECK(cap.count == 2, "live swap emitted model-updated");
    CHECK(cap.last_err == 0, "live swap succeeded with err=0");
    CHECK(strcmp(cap.last_path, model_b) == 0, "live swap signal reported model_b path");

    gchar *got_path = NULL;
    g_object_get(infer, "model-engine-file", &got_path, NULL);
    CHECK(got_path && strcmp(got_path, model_b) == 0,
          "model-engine-file property reflects model_b");
    g_free(got_path);

    /* Frame 2 runs model B -> class 1. */
    int cls2 = push_and_first_class(src, sink, 1);
    CHECK(cls2 == 1, "after swap: model B predicts class 1");
    CHECK(g_mock.runs2 == 1, "after swap: mock ran model B");

    /* Failed live swaps while PLAYING must emit err != 0 and keep model B alive. */
    g_object_set(infer, "model-engine-file", missing_onnx, NULL);
    CHECK(cap.count == 3 && cap.last_err != 0 && strcmp(cap.last_path, missing_onnx) == 0,
          "missing ONNX emits err != 0");

    g_object_set(infer, "model-engine-file", bad_engine, NULL);
    CHECK(cap.count == 4 && cap.last_err != 0 && strcmp(cap.last_path, bad_engine) == 0,
          "non-portable .engine emits err != 0");

    g_object_set(infer, "model-engine-file", "", NULL);
    CHECK(cap.count == 5 && cap.last_err != 0 && cap.last_path[0] == '\0',
          "empty path while PLAYING emits err != 0");

    g_object_get(infer, "model-engine-file", &got_path, NULL);
    CHECK(got_path && strcmp(got_path, model_b) == 0,
          "failed live swaps preserve last working model_b path");
    g_free(got_path);

    /* Frame 3 still runs model B -> class 1. */
    int cls3 = push_and_first_class(src, sink, 2);
    CHECK(cls3 == 1 && g_mock.runs2 == 2, "after failed swaps: model B continues serving frames");

    /* Live swap to .mxr while MAINSTREAM_MIGRAPHX_GRAPH=1 succeeds (graph replay note). */
    g_setenv("MAINSTREAM_MIGRAPHX_GRAPH", "1", TRUE);
    g_object_set(infer, "model-engine-file", model_c, NULL);
    g_unsetenv("MAINSTREAM_MIGRAPHX_GRAPH");
    CHECK(cap.count == 6 && cap.last_err == 0 && strcmp(cap.last_path, model_c) == 0,
          "live swap to .mxr succeeds with err=0");

    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    mock_reset();

    g_unlink(model_a);
    g_unlink(model_b);
    g_unlink(model_c);
    g_unlink(bad_engine);
    g_unlink(cfg_path);
    g_rmdir(dir);
    g_free(model_a);
    g_free(model_b);
    g_free(model_c);
    g_free(bad_engine);
    g_free(missing_onnx);
    g_free(cfg_path);
    g_free(dir);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvinfer_register(NULL), "nvinfer registered");
    test_signal_and_property_contract();
    test_live_model_update_pipeline();
    if (g_fail) {
        fprintf(stderr, "FAILED %d checks\n", g_fail);
        return 1;
    }
    printf("PASS: nvinfer on-the-fly model update contract\n");
    return 0;
}
