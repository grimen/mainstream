/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * input-tensor-from-meta on the CPU, with the stand-in MgxApi
 * (nvinfer_mock_mgx.h). A pad probe attaches the batch-level
 * GstNvDsPreProcessBatchMeta that nvdspreprocess would produce
 * (includes/nvdspreprocess_meta.h), with a host FP32 tensor.
 *
 * Contract (src/gst-plugins/gst-nvinfer gstnvinfer.cpp and
 * gstnvinfer_meta_utils.cpp, Gst-nvinfer docs):
 *  - with input-tensor-from-meta nvinfer runs on the attached tensor, one
 *    unit per ROI, and skips its own scaling;
 *  - detections map back with (x - offset) / scale_ratio + roi origin;
 *  - clip-object-outside-roi (default on) clips them to the ROI;
 *  - a classifier on an object ROI labels that object; on a sequence
 *    (rank-5) tensor the classifier meta goes to the ROI;
 *  - metadata that cannot be consumed is a stream error.
 */
#include <gst/gst.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "gstnvinfer.h"
#include "nvdspreprocess_meta.h"
#include "nvinfer_mock_mgx.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gchar *g_dir;
static gchar *g_model;

static bool near_f(float a, float b)
{
    return fabsf(a - b) < 1e-3f;
}

static gchar *write_file(const char *name, const char *body)
{
    gchar *path = g_build_filename(g_dir, name, NULL);
    CHECK(g_file_set_contents(path, body, -1, NULL), "write temp file");
    return path;
}

/* What the probe attaches to each buffer. */
struct Inject {
    std::vector<int> shape;
    std::vector<float> data;
    float roi_left, roi_top, roi_width, roi_height;
    double scale, offset_left, offset_top;
    bool object; /* ROI is an object (secondary) */
    int rank_override;
};

static void free_preprocess_meta(gpointer data, gpointer)
{
    NvDsUserMeta *user = (NvDsUserMeta *)data;
    auto *pm = (GstNvDsPreProcessBatchMeta *)user->user_meta_data;
    if (!pm)
        return;
    g_free(pm->tensor_meta->raw_tensor_buffer);
    delete pm->tensor_meta;
    delete pm;
    user->user_meta_data = NULL;
}

static gpointer copy_preprocess_meta(gpointer data, gpointer)
{
    NvDsUserMeta *user = (NvDsUserMeta *)data;
    auto *src = (GstNvDsPreProcessBatchMeta *)user->user_meta_data;
    auto *dst = new GstNvDsPreProcessBatchMeta(*src);
    dst->tensor_meta = new NvDsPreProcessTensorMeta(*src->tensor_meta);
    dst->tensor_meta->raw_tensor_buffer =
        g_memdup2(src->tensor_meta->raw_tensor_buffer, src->tensor_meta->buffer_size);
    return dst;
}

static GstPadProbeReturn attach_tensor(GstPad *, GstPadProbeInfo *info, gpointer data)
{
    Inject *in = (Inject *)data;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 64;
    fm->source_frame_height = 64;
    fm->pipeline_width = 64;
    fm->pipeline_height = 64;
    nvds_add_frame_meta_to_batch(batch, fm);
    NvDsObjectMeta *obj = NULL;
    if (in->object) {
        obj = nvds_acquire_obj_meta_from_pool(batch);
        obj->unique_component_id = 1;
        obj->object_id = UNTRACKED_OBJECT_ID;
        obj->rect_params.left = in->roi_left;
        obj->rect_params.top = in->roi_top;
        obj->rect_params.width = in->roi_width;
        obj->rect_params.height = in->roi_height;
        nvds_add_obj_meta_to_frame(fm, obj, NULL);
    }
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    m->meta_type = NVDS_BATCH_GST_META;

    auto *tm = new NvDsPreProcessTensorMeta();
    tm->tensor_shape = in->shape;
    tm->data_type = NvDsDataType_FP32;
    tm->buffer_size = in->data.size() * sizeof(float);
    tm->raw_tensor_buffer = g_memdup2(in->data.data(), tm->buffer_size);
    tm->tensor_name = "input";
    tm->gpu_id = 0;
    auto *pm = new GstNvDsPreProcessBatchMeta();
    pm->tensor_meta = tm;
    pm->target_unique_ids.push_back(2); /* gie-unique-id below */
    NvDsRoiMeta roi = {};
    roi.roi.left = in->roi_left;
    roi.roi.top = in->roi_top;
    roi.roi.width = in->roi_width;
    roi.roi.height = in->roi_height;
    roi.frame_meta = fm;
    roi.object_meta = obj;
    roi.scale_ratio_x = roi.scale_ratio_y = in->scale;
    roi.offset_left = in->offset_left;
    roi.offset_top = in->offset_top;
    pm->roi_vector.push_back(roi);

    NvDsUserMeta *user = nvds_acquire_user_meta_from_pool(batch);
    user->user_meta_data = pm;
    user->base_meta.meta_type = (NvDsMetaType)NVDS_PREPROCESS_BATCH_META;
    user->base_meta.copy_func = copy_preprocess_meta;
    user->base_meta.release_func = free_preprocess_meta;
    nvds_add_user_meta_to_batch(batch, user);
    return GST_PAD_PROBE_OK;
}

struct Result {
    guint objects;
    float left, top, width, height;
    gchar label[64];
    gchar roi_label[64];
};

static void on_handoff(GstElement *, GstBuffer *buf, GstPad *, gpointer data)
{
    Result *r = (Result *)data;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch || !batch->frame_meta_list)
        return;
    NvDsFrameMeta *fm = (NvDsFrameMeta *)batch->frame_meta_list->data;
    for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *o = (NvDsObjectMeta *)l->data;
        if (o->unique_component_id == 2) {
            r->objects++;
            r->left = o->rect_params.left;
            r->top = o->rect_params.top;
            r->width = o->rect_params.width;
            r->height = o->rect_params.height;
        }
        for (NvDsMetaList *c = o->classifier_meta_list; c; c = c->next) {
            NvDsClassifierMeta *cm = (NvDsClassifierMeta *)c->data;
            if (cm->label_info_list)
                g_strlcpy(r->label, ((NvDsLabelInfo *)cm->label_info_list->data)->result_label,
                          sizeof r->label);
        }
    }
    for (NvDsMetaList *l = batch->batch_user_meta_list; l; l = l->next) {
        NvDsUserMeta *u = (NvDsUserMeta *)l->data;
        if (u->base_meta.meta_type != (NvDsMetaType)NVDS_PREPROCESS_BATCH_META)
            continue;
        auto *pm = (GstNvDsPreProcessBatchMeta *)u->user_meta_data;
        for (auto &roi : pm->roi_vector)
            for (NvDsMetaList *c = roi.classifier_meta_list; c; c = c->next) {
                NvDsClassifierMeta *cm = (NvDsClassifierMeta *)c->data;
                if (cm->label_info_list)
                    g_strlcpy(r->roi_label,
                              ((NvDsLabelInfo *)cm->label_info_list->data)->result_label,
                              sizeof r->roi_label);
            }
    }
}

/* Runs one buffer through appsrc ! nvinfer ! fakesink with the tensor
 * attached. Returns TRUE on EOS, FALSE on an error message. */
static gboolean run(const char *props, Inject *in, Result *r)
{
    memset(r, 0, sizeof *r);
    gchar *body = g_strdup_printf("[property]\nonnx-file=%s\ngie-unique-id=2\n"
                                  "input-tensor-from-meta=1\n%s",
                                  g_model, props);
    gchar *cfg = write_file("pre.txt", body);
    gchar *desc = g_strdup_printf("appsrc name=src format=time caps=video/x-raw,format=NV12,"
                                  "width=64,height=64,framerate=30/1 ! nvinfer name=inf "
                                  "config-file-path=%s ! fakesink name=sink signal-handoffs=true",
                                  cfg);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    g_free(cfg);
    g_free(body);
    if (!pipe) {
        g_clear_error(&err);
        CHECK(0, "pipeline parses");
        return FALSE;
    }
    GstElement *inf = gst_bin_get_by_name(GST_BIN(pipe), "inf");
    GstPad *pad = gst_element_get_static_pad(inf, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, attach_tensor, in, NULL);
    gst_object_unref(pad);
    gst_object_unref(inf);
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    g_signal_connect(sink, "handoff", G_CALLBACK(on_handoff), r);
    gst_object_unref(sink);
    GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 64 * 64 * 3 / 2, NULL);
    gst_buffer_memset(buf, 0, 0x80, 64 * 64 * 3 / 2);
    GST_BUFFER_PTS(buf) = 0;
    GstFlowReturn ret;
    g_signal_emit_by_name(src, "push-buffer", buf, &ret);
    gst_buffer_unref(buf);
    g_signal_emit_by_name(src, "end-of-stream", &ret);
    gst_object_unref(src);
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg = gst_bus_timed_pop_filtered(
        bus, 20 * GST_SECOND, (GstMessageType)(GST_MESSAGE_EOS | GST_MESSAGE_ERROR));
    gboolean eos = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(pipe);
    return eos;
}

static std::vector<float> ramp(size_t n)
{
    std::vector<float> v(n);
    for (size_t i = 0; i < n; i++)
        v[i] = (float)i * 0.25f;
    return v;
}

/* Primary detector on a 16x16 tensor of the ROI (8, 8, 32, 32), scale 0.5.
 * Without infer-dims the program is compiled for the tensor's shape. */
static void test_detector_roi(void)
{
    /* Two boxes (cx, cy, w, h, s0, s1) in network pixels. */
    static const float rows[] = {8, 8, 8, 8, 0.9f, 0.f, 14, 4, 8, 4, 0.f, 0.8f};
    int64_t sh[3] = {1, 2, 6};
    mock_reset();
    mock_output("dets", sh, 3, rows, sizeof rows, NV_PROV_FLOAT);
    Inject in = {{1, 3, 16, 16}, ramp(3 * 16 * 16), 8, 8, 32, 32, 0.5, 0, 0, false, 0};
    Result r;
    CHECK(run("network-type=0\nnum-detected-classes=2\ncluster-mode=4\n[class-attrs-all]\n"
              "pre-cluster-threshold=0.5\n",
              &in, &r),
          "detector on tensor meta reaches EOS");
    CHECK(g_mock.in_rank == 4 && g_mock.in_shape[1] == 3 && g_mock.in_shape[2] == 16 &&
              g_mock.in_shape[3] == 16,
          "program compiled for the tensor shape");
    CHECK(g_mock.in_data && memcmp(g_mock.in_data, in.data.data(), in.data.size() * 4) == 0,
          "network ran on the attached tensor");
    CHECK(r.objects == 2, "both boxes attached");
    /* Second box: (10, 2, 8, 4) -> (28, 12, 16, 8); right edge 44 clipped to
     * the ROI's 40. It is the last one attached. */
    CHECK(near_f(r.left, 28.f) && near_f(r.top, 12.f) && near_f(r.width, 12.f) &&
              near_f(r.height, 8.f),
          "box mapped through the ROI transform and clipped to the ROI");

    /* clip-object-outside-roi=0 keeps the box as mapped. */
    mock_reset();
    mock_output("dets", sh, 3, rows, sizeof rows, NV_PROV_FLOAT);
    CHECK(run("network-type=0\nnum-detected-classes=2\ncluster-mode=4\n"
              "clip-object-outside-roi=0\n[class-attrs-all]\npre-cluster-threshold=0.5\n",
              &in, &r),
          "unclipped run reaches EOS");
    CHECK(near_f(r.width, 16.f), "box not clipped when clipping is off");
}

/* Secondary classifier on an object ROI labels that object. */
static void test_object_classifier(void)
{
    static const float prob[3] = {0.1f, 0.2f, 0.7f};
    int64_t sh[2] = {1, 3};
    gchar *labels = write_file("labels.txt", "cat;dog;bird\n");
    gchar *props = g_strdup_printf("network-type=1\nprocess-mode=2\ninfer-dims=3;8;8\n"
                                   "labelfile-path=%s\n",
                                   labels);
    mock_reset();
    mock_output("prob", sh, 2, prob, sizeof prob, NV_PROV_FLOAT);
    Inject in = {{1, 3, 8, 8}, ramp(3 * 8 * 8), 4, 4, 16, 16, 0.5, 0, 0, true, 0};
    Result r;
    CHECK(run(props, &in, &r), "object classifier reaches EOS");
    CHECK(strcmp(r.label, "bird") == 0, "object labelled from its ROI tensor");

    /* infer-dims that differ from the tensor are an error. */
    g_free(props);
    props = g_strdup_printf("network-type=1\nprocess-mode=2\ninfer-dims=3;4;4\n"
                            "labelfile-path=%s\n",
                            labels);
    mock_reset();
    mock_output("prob", sh, 2, prob, sizeof prob, NV_PROV_FLOAT);
    CHECK(!run(props, &in, &r), "tensor that does not match infer-dims is a stream error");
    g_free(props);
    g_free(labels);
}

/* A sequence tensor [N, C, S, H, W] feeds a full-frame classifier; the label
 * is attached to the ROI meta (DS 3D action recognition). */
static void test_sequence_classifier(void)
{
    static const float prob[3] = {0.6f, 0.3f, 0.1f};
    int64_t sh[2] = {1, 3};
    gchar *labels = write_file("labels.txt", "walk;run;sit\n");
    gchar *props = g_strdup_printf("network-type=1\nprocess-mode=1\nlabelfile-path=%s\n", labels);
    mock_reset();
    mock_output("prob", sh, 2, prob, sizeof prob, NV_PROV_FLOAT);
    Inject in = {{1, 3, 2, 4, 4}, ramp(3 * 2 * 4 * 4), 0, 0, 64, 64, 1.0, 0, 0, false, 0};
    Result r;
    CHECK(run(props, &in, &r), "sequence classifier reaches EOS");
    CHECK(g_mock.in_rank == 5 && g_mock.in_shape[2] == 2, "rank-5 input bound");
    CHECK(strcmp(r.roi_label, "walk") == 0, "label attached to the ROI");
    g_free(props);
    g_free(labels);
}

/* Malformed tensor metadata (rank 3) is a stream error, not a silent skip. */
static void test_bad_tensor_meta(void)
{
    float zero = 0.f;
    int64_t sh[2] = {1, 1};
    mock_reset();
    mock_output("out", sh, 2, &zero, sizeof zero, NV_PROV_FLOAT);
    Inject in = {{3, 4, 4}, ramp(48), 0, 0, 64, 64, 1.0, 0, 0, false, 0};
    Result r;
    CHECK(!run("network-type=100\n", &in, &r), "rank-3 tensor meta fails the stream");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvinfer_register(NULL), "register nvinfer");
    g_dir = g_dir_make_tmp("nvinfer-mock-pre-XXXXXX", NULL);
    g_model = write_file("model.onnx", "stand-in model bytes");
    test_detector_roi();
    test_object_classifier();
    test_sequence_classifier();
    test_bad_tensor_meta();
    mock_reset();
    if (g_fail) {
        fprintf(stderr, "%d failure(s)\n", g_fail);
        return 1;
    }
    printf("nvinfer mock preprocess: ok\n");
    return 0;
}
