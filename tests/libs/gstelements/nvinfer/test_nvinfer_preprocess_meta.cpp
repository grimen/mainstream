/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Contract: DS preprocess batch tensor metadata is consumed by nvinfer when
 * input-tensor-from-meta is enabled. The output of tiny_add is irrelevant:
 * the input dump proves which tensor reached the provider. */
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gstnvdspreprocess.h"
#include "gstnvinfer.h"
#include "gstnvdsmeta.h"
#include "nvdspreprocess_meta.h"
#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvinfer_test_parse_expect.h"
#include "preprocess_meta_bridge.h"
#include "preprocess_hip.h"
#include "preprocess_tensor.h"

#ifndef NVINFER_REPO_ROOT
#define NVINFER_REPO_ROOT "."
#endif
#ifndef NVINFER_MUX_PLUGIN
#define NVINFER_MUX_PLUGIN ""
#endif

static int fail;
#define CHECK(c, message)                                                                          \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL: %s\n", message);                                                \
            fail++;                                                                                \
        }                                                                                          \
    } while (0)

static void expect_pipeline_eos(const char *launch, const char *label,
                                GstPadProbeCallback probe = NULL, gpointer probe_data = NULL,
                                const char *probe_element = "pre")
{
    GError *error = NULL;
    GstElement *pipe = gst_parse_launch(launch, &error);
    CHECK(pipe != NULL, label);
    if (pipe) {
        if (probe) {
            GstElement *pre = gst_bin_get_by_name(GST_BIN(pipe), probe_element);
            if (pre) {
                GstPad *pad = gst_element_get_static_pad(pre, "src");
                if (pad) {
                    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, probe, probe_data, NULL);
                    gst_object_unref(pad);
                }
                gst_object_unref(pre);
            }
        }
        GstBus *bus = gst_element_get_bus(pipe);
        CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
              "start tensor-meta pipeline");
        GstMessage *msg = gst_bus_timed_pop_filtered(
            bus, 120 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *pipeline_error = NULL;
            gchar *debug = NULL;
            gst_message_parse_error(msg, &pipeline_error, &debug);
            fprintf(stderr, "%s: %s (%s)\n", label, pipeline_error ? pipeline_error->message : "?",
                    debug ? debug : "?");
            g_clear_error(&pipeline_error);
            g_free(debug);
        }
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, label);
        if (msg)
            gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }
    g_clear_error(&error);
}

typedef struct {
    int saw_sources;
    int saw_distinct_pixels;
} SourceTensorProbe;

static GstPadProbeReturn source_tensor_probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    SourceTensorProbe *probe = (SourceTensorProbe *)data;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    if (!batch || !batch->batch_user_meta_list)
        return GST_PAD_PROBE_OK;
    auto *pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
                   ->user_meta_data;
    if (!pm || !pm->tensor_meta || pm->roi_vector.size() != 2 ||
        pm->tensor_meta->data_type != NvDsDataType_FP32 || !pm->roi_vector[0].frame_meta ||
        !pm->roi_vector[1].frame_meta)
        return GST_PAD_PROBE_OK;
    guint first = pm->roi_vector[0].frame_meta->source_id;
    guint second = pm->roi_vector[1].frame_meta->source_id;
    if (!((first == 0 && second == 1) || (first == 1 && second == 0)))
        return GST_PAD_PROBE_OK;
    probe->saw_sources = 1;
    float values[2 * 3 * 8 * 8] = {};
    if (nvdspreprocess_hip_copy_to_host(values, pm->tensor_meta->raw_tensor_buffer,
                                        sizeof values) != 0)
        return GST_PAD_PROBE_OK;
    float first_r = values[0], first_b = values[2 * 64];
    float second_r = values[3 * 64], second_b = values[5 * 64];
    probe->saw_distinct_pixels = (first == 0 && first_r > first_b && second_b > second_r) ||
                                 (first == 1 && first_b > first_r && second_r > second_b);
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn scaled_detection_probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    int *matched = (int *)data;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    for (GList *fl = batch ? batch->frame_meta_list : NULL; fl; fl = fl->next) {
        auto *frame = (NvDsFrameMeta *)fl->data;
        if (frame->source_frame_height != 240 || frame->pipeline_height != 480)
            continue;
        for (GList *ol = frame->obj_meta_list; ol; ol = ol->next) {
            auto *obj = (NvDsObjectMeta *)ol->data;
            if (obj->rect_params.top > 240.f && obj->rect_params.top < 300.f)
                *matched = 1;
        }
    }
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn inject_fractional_object(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)data;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    buf = gst_buffer_make_writable(buf);
    GST_PAD_PROBE_INFO_DATA(info) = buf;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_frame_width = 4;
    frame->source_frame_height = 4;
    frame->pipeline_width = 4;
    frame->pipeline_height = 4;
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->unique_component_id = 7;
    obj->class_id = 2;
    obj->rect_params.left = 0.5f;
    obj->rect_params.top = 0.5f;
    obj->rect_params.width = 3.f;
    obj->rect_params.height = 3.f;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    if (meta)
        meta->meta_type = NVDS_BATCH_GST_META;
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn sgie_child_probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    int *matched = (int *)data;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    for (GList *fl = batch ? batch->frame_meta_list : NULL; fl; fl = fl->next) {
        auto *frame = (NvDsFrameMeta *)fl->data;
        for (GList *ol = frame->obj_meta_list; ol; ol = ol->next) {
            auto *obj = (NvDsObjectMeta *)ol->data;
            if (obj->parent && obj->class_id == (gint)NVINFER_TEST_PARSE_CLASS_ID &&
                obj->rect_params.top > 1.9f && obj->rect_params.top < 2.1f &&
                obj->rect_params.height > 0.9f && obj->rect_params.height < 1.1f)
                *matched = 1;
        }
    }
    return GST_PAD_PROBE_OK;
}

typedef struct {
    int widths[2];
    int count;
} ObjectWidths;

static gboolean collect_object_width(const NvInferPreprocessUnit *unit, gpointer data)
{
    ObjectWidths *widths = (ObjectWidths *)data;
    if (!unit->object || widths->count >= 2)
        return FALSE;
    widths->widths[widths->count++] = (int)unit->object->rect_params.width;
    return TRUE;
}

static void test_copied_untracked_object_rebinding(void)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 4, 4);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, 64, info.size);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map copied object frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_frame_width = 4;
    frame->source_frame_height = 4;
    nvds_add_frame_meta_to_batch(batch, frame);
    for (int width : {2, 3}) {
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        obj->unique_component_id = 7;
        obj->class_id = 4;
        obj->object_id = UNTRACKED_OBJECT_ID;
        obj->rect_params.left = 0;
        obj->rect_params.top = 0;
        obj->rect_params.width = (float)width;
        obj->rect_params.height = (float)width;
        nvds_add_obj_meta_to_frame(frame, obj, NULL);
    }
    NvDsPreprocessCfg cfg;
    cfg.process_on_frame = FALSE;
    cfg.network_input_shape = {2, 3, 2, 2};
    cfg.target_unique_ids.push_back(1);
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "prepare two untracked object tensors");
    NvDsBatchMeta *copy = (NvDsBatchMeta *)nvds_batch_meta_copy_func(batch, NULL);
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
    ObjectWidths widths = {};
    gchar *error = NULL;
    int n = nvinfer_preprocess_meta_foreach(copy, 1, 0, collect_object_width, &widths, &error);
    CHECK(n == 2 && widths.count == 2 && widths.widths[0] == 2 && widths.widths[1] == 3,
          "copied metadata rebinds distinct untracked objects by full geometry");
    g_free(error);
    error = NULL;
    auto *pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)copy->batch_user_meta_list->data)
                   ->user_meta_data;
    size_t saved_bytes = pm->tensor_meta->buffer_size;
    pm->tensor_meta->buffer_size = saved_bytes - sizeof(float);
    widths.count = 0;
    CHECK(nvinfer_preprocess_meta_foreach(copy, 1, 0, collect_object_width, &widths, &error) ==
                  -1 &&
              widths.count == 0 && error &&
              strcmp(error, "preprocess tensor shape, ROI count, or byte size is invalid") == 0,
          "short tensor buffer rejects before any callback with shape diagnostic");
    pm->tensor_meta->buffer_size = saved_bytes;
    g_free(error);
    error = NULL;
    auto *copied_frame = (NvDsFrameMeta *)copy->frame_meta_list->data;
    auto *second = (NvDsObjectMeta *)g_list_last(copied_frame->obj_meta_list)->data;
    float saved_width = second->rect_params.width;
    float saved_height = second->rect_params.height;
    second->rect_params.width = 2.f;
    second->rect_params.height = 2.f;
    widths.count = 0;
    CHECK(nvinfer_preprocess_meta_foreach(copy, 1, 0, collect_object_width, &widths, &error) ==
                  -1 &&
              widths.count == 0 && error &&
              strcmp(error, "preprocess ROI frame or object identity is absent") == 0,
          "ambiguous copied objects reject before any callback with identity diagnostic");
    second->rect_params.width = saved_width;
    second->rect_params.height = saved_height;
    g_free(error);
    nvds_destroy_batch_meta(copy);
}

/* DS gstnvinfer.cpp skips a targeted preprocess batch meta whose
 * tensor_meta is NULL (nvdspreprocess attaches one for a batch the custom
 * library did not turn into a tensor) and goes on to the next one. */
static gboolean count_unit(const NvInferPreprocessUnit *unit, gpointer data)
{
    (void)unit;
    (*(int *)data)++;
    return TRUE;
}

static void test_roi_only_meta_is_skipped(void)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 4, 4);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, 64, info.size);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map ROI-only frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_frame_width = 4;
    frame->source_frame_height = 4;
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 2, 2};
    cfg.target_unique_ids.push_back(1);
    NvDsRoiMeta roi = {};
    roi.roi.width = 4.f;
    roi.roi.height = 4.f;
    roi.frame_meta = frame;
    CHECK(nvdspreprocess_publish_rois(batch, &cfg, &roi, 1), "attach ROI-only meta");
    int units = 0;
    gchar *error = NULL;
    CHECK(nvinfer_preprocess_meta_foreach(batch, 1, 0, count_unit, &units, &error) == 0 && !error &&
              units == 0,
          "ROI-only meta is skipped without an error");
    g_free(error);
    error = NULL;
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "attach a tensor after the ROI-only meta");
    CHECK(nvinfer_preprocess_meta_foreach(batch, 1, 0, count_unit, &units, &error) == 1 &&
              units == 1,
          "the tensor after a ROI-only meta is consumed");
    g_free(error);
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdspreprocess_register(NULL), "register preprocess");
    CHECK(gst_nvinfer_register(NULL), "register nvinfer");
    test_copied_untracked_object_rebinding();
    test_roi_only_meta_is_skipped();
    NvInferCfg parsed;
    nvinfer_cfg_init(&parsed);
    char directory[] = "/tmp/nvinfer-preprocess-meta-XXXXXX";
    if (!mkdtemp(directory))
        return 1;
    char prefile[512], inferfile[512], model[512], olddir[1024];
    snprintf(prefile, sizeof prefile, "%s/pre.txt", directory);
    snprintf(inferfile, sizeof inferfile, "%s/infer.txt", directory);
    snprintf(model, sizeof model, "%s/tests/models/tiny_add.onnx", NVINFER_REPO_ROOT);
    FILE *f = fopen(prefile, "w");
    CHECK(f != NULL, "write preprocess config");
    if (!f)
        return 1;
    fputs("[property]\nnetwork-input-shape=1;3;8;8\ntarget-unique-ids=1\n"
          "[user-configs]\npixel-normalization-factor=0.5\n"
          "[group-0]\nsrc-ids=0\nprocess-on-roi=0\n",
          f);
    fclose(f);
    f = fopen(inferfile, "w");
    CHECK(f != NULL, "write nvinfer config");
    if (!f)
        return 1;
    fprintf(f,
            "[property]\nonnx-file=%s\nbatch-size=1\nnetwork-mode=0\n"
            "network-type=100\ninfer-dims=3;8;8\ngie-unique-id=1\n"
            "input-tensor-from-meta=1\ndump-input-tensor=1\n",
            model);
    fclose(f);
    GError *err = NULL;
    CHECK(nvinfer_cfg_parse_ini(&parsed, inferfile, &err),
          "input-tensor-from-meta accepted in portable config");
    g_clear_error(&err);
    nvinfer_cfg_clear(&parsed);
    if (!nvinfer_engine_hip_available()) {
        printf("SKIP no HIP\n");
        return fail ? 1 : 0;
    }
    getcwd(olddir, sizeof olddir);
    CHECK(chdir(directory) == 0, "enter isolated output directory");
    char launch[1500];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=1 pattern=red ! "
             "video/x-raw,format=RGBA,width=8,height=8,framerate=1/1 ! "
             "nvdspreprocess name=pre config-file=%s ! nvinfer config-file-path=%s ! "
             "fakesink sync=false",
             prefile, inferfile);
    GstElement *pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "parse preprocess to inference pipeline");
    if (pipe) {
        GstBus *bus = gst_element_get_bus(pipe);
        CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
              "start preprocess to inference pipeline");
        GstMessage *msg = gst_bus_timed_pop_filtered(
            bus, 120 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "preprocess to inference EOS");
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *pipeline_error = NULL;
            gchar *debug = NULL;
            gst_message_parse_error(msg, &pipeline_error, &debug);
            fprintf(stderr, "pipeline: %s (%s)\n", pipeline_error ? pipeline_error->message : "?",
                    debug ? debug : "?");
            g_clear_error(&pipeline_error);
            g_free(debug);
        }
        if (msg)
            gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }
    FILE *dump = fopen("ip_tensor_dump.bin", "rb");
    CHECK(dump != NULL, "nvinfer dumped the consumed tensor");
    if (dump) {
        float values[3 * 8 * 8];
        CHECK(fread(values, sizeof(float), G_N_ELEMENTS(values), dump) == G_N_ELEMENTS(values),
              "full preprocess tensor reached nvinfer");
        CHECK(values[0] > 100.f && values[0] < 130.f && values[64] == 0.f && values[128] == 0.f,
              "nvinfer consumed nonzero normalized metadata, not raw red pixels");
        fclose(dump);
    }
    CHECK(nvinfer_engine_last_input_device() == 1,
          "MIGraphX received the preprocess tensor on the device");
    CHECK(nvinfer_engine_input_tensor_d2h_count() == 0,
          "preprocess input avoided tensor device-to-host staging");

    char prebatch[512], inferbatch[512], preempty[512], inferempty[512];
    char prehost[512], inferhost[512], presgie[512], infersgie[512];
    snprintf(prebatch, sizeof prebatch, "%s/pre-batch.txt", directory);
    snprintf(inferbatch, sizeof inferbatch, "%s/infer-batch.txt", directory);
    snprintf(preempty, sizeof preempty, "%s/pre-empty.txt", directory);
    snprintf(inferempty, sizeof inferempty, "%s/infer-empty.txt", directory);
    snprintf(prehost, sizeof prehost, "%s/pre-host.txt", directory);
    snprintf(inferhost, sizeof inferhost, "%s/infer-host.txt", directory);
    snprintf(presgie, sizeof presgie, "%s/pre-sgie.txt", directory);
    snprintf(infersgie, sizeof infersgie, "%s/infer-sgie.txt", directory);
    f = fopen(prebatch, "w");
    CHECK(f != NULL, "write batch-two preprocess config");
    if (f) {
        fputs("[property]\nnetwork-input-shape=2;3;8;8\ntarget-unique-ids=2\n"
              "[user-configs]\npixel-normalization-factor=0.5\n",
              f);
        fclose(f);
    }
    f = fopen(inferbatch, "w");
    CHECK(f != NULL, "write batch-two nvinfer config");
    if (f) {
        fprintf(f,
                "[property]\nonnx-file=%s\nbatch-size=2\nnetwork-mode=0\n"
                "network-type=100\ninfer-dims=3;8;8\ngie-unique-id=2\n"
                "input-tensor-from-meta=1\n",
                model);
        fclose(f);
    }
    GstPlugin *mux = gst_plugin_load_file(NVINFER_MUX_PLUGIN, &err);
    CHECK(mux != NULL, "load native nvstreammux plugin");
    if (mux)
        gst_object_unref(mux);
    g_clear_error(&err);
    uint64_t before = nvinfer_engine_preprocess_provider_runs();
    int device_reads = nvinfer_engine_device_surface_reads();
    snprintf(launch, sizeof launch,
             "nvstreammux name=m batch-size=2 width=8 height=8 batched-push-timeout=1000000 ! "
             "nvdspreprocess name=pre config-file=%s ! nvinfer config-file-path=%s ! "
             "fakesink sync=false "
             "videotestsrc num-buffers=1 pattern=red ! "
             "video/x-raw,format=RGBA,width=8,height=8,framerate=1/1 ! m.sink_0 "
             "videotestsrc num-buffers=1 pattern=blue ! "
             "video/x-raw,format=RGBA,width=8,height=8,framerate=1/1 ! m.sink_1",
             prebatch, inferbatch);
    SourceTensorProbe tensor_probe = {};
    expect_pipeline_eos(launch, "two-source device tensor-meta inference EOS", source_tensor_probe,
                        &tensor_probe);
    CHECK(tensor_probe.saw_sources && tensor_probe.saw_distinct_pixels,
          "both provider inputs originate from their distinct mux source pixels");
    CHECK(nvinfer_engine_preprocess_provider_runs() == before + 2,
          "batch-size two runs both ROI tensors on the provider");
    CHECK(nvinfer_engine_device_surface_reads() > device_reads,
          "nvinfer receives native device mux surface");
    CHECK(nvinfer_engine_input_tensor_d2h_count() == 0,
          "two-source provider inputs avoid device-to-host staging");

    f = fopen(prehost, "w");
    CHECK(f != NULL, "write scaled host mux preprocess config");
    if (f) {
        fputs("[property]\nnetwork-input-shape=1;3;240;640\ntarget-unique-ids=4\n"
              "[group-0]\nsrc-ids=0\nprocess-on-roi=1\n"
              "roi-params-src-0=0;240;640;240\n",
              f);
        fclose(f);
    }
    f = fopen(inferhost, "w");
    CHECK(f != NULL, "write scaled host mux detector config");
    if (f) {
        fprintf(f,
                "[property]\nnetwork-type=0\nbatch-size=1\nnum-detected-classes=80\n"
                "gie-unique-id=4\ninfer-dims=3;240;640\ninput-tensor-from-meta=1\n"
                "custom-lib-path=%s\nparse-bbox-func-name=%s\n",
                NVINFER_TEST_PARSE_LIB, NVINFER_TEST_PARSE_FUNC_NAME);
        fclose(f);
    }
    snprintf(launch, sizeof launch,
             "nvstreammux name=m batch-size=1 width=640 height=480 "
             "nvbuf-memory-type=1 batched-push-timeout=1000000 ! "
             "nvdspreprocess config-file=%s ! "
             "nvinfer name=infer config-file-path=%s ! fakesink sync=false "
             "videotestsrc num-buffers=1 pattern=red ! "
             "video/x-raw,format=RGBA,width=320,height=240,framerate=1/1 ! m.sink_0",
             prehost, inferhost);
    int scaled_detection = 0;
    expect_pipeline_eos(launch, "scaled host mux ROI detection EOS", scaled_detection_probe,
                        &scaled_detection, "infer");
    CHECK(scaled_detection, "scaled host mux detection lands in sampled lower-half ROI");

    f = fopen(presgie, "w");
    CHECK(f != NULL, "write fractional SGIE preprocess config");
    if (f) {
        fputs("[property]\nprocess-on-frame=0\nnetwork-input-shape=1;3;30;30\n"
              "target-unique-ids=5\n",
              f);
        fclose(f);
    }
    f = fopen(infersgie, "w");
    CHECK(f != NULL, "write fractional SGIE detector config");
    if (f) {
        fprintf(f,
                "[property]\nnetwork-type=0\nprocess-mode=2\nbatch-size=1\n"
                "num-detected-classes=80\ngie-unique-id=5\n"
                "infer-dims=3;30;30\ninput-tensor-from-meta=1\n"
                "clip-object-outside-roi=1\ncrop-objects-to-roi-boundary=1\n"
                "custom-lib-path=%s\n"
                "parse-bbox-func-name=%s\n",
                NVINFER_TEST_PARSE_LIB, NVINFER_TEST_PARSE_FUNC_NAME);
        fclose(f);
    }
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=1 pattern=red ! "
             "video/x-raw,format=RGBA,width=4,height=4,framerate=1/1 ! "
             "identity name=inject ! nvdspreprocess config-file=%s ! "
             "nvinfer name=infer config-file-path=%s ! fakesink sync=false",
             presgie, infersgie);
    pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "parse fractional SGIE tensor pipeline");
    if (pipe) {
        GstElement *inject = gst_bin_get_by_name(GST_BIN(pipe), "inject");
        GstElement *infer = gst_bin_get_by_name(GST_BIN(pipe), "infer");
        GstPad *inject_pad = gst_element_get_static_pad(inject, "src");
        GstPad *infer_pad = gst_element_get_static_pad(infer, "src");
        int child = 0;
        gst_pad_add_probe(inject_pad, GST_PAD_PROBE_TYPE_BUFFER, inject_fractional_object, NULL,
                          NULL);
        gst_pad_add_probe(infer_pad, GST_PAD_PROBE_TYPE_BUFFER, sgie_child_probe, &child, NULL);
        GstBus *bus = gst_element_get_bus(pipe);
        gst_element_set_state(pipe, GST_STATE_PLAYING);
        GstMessage *msg = gst_bus_timed_pop_filtered(
            bus, 120 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS,
              "fractional SGIE tensor pipeline EOS");
        CHECK(child, "SGIE child clips to sampled integer producer ROI");
        if (msg)
            gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(inject_pad);
        gst_object_unref(infer_pad);
        gst_object_unref(inject);
        gst_object_unref(infer);
        gst_object_unref(pipe);
    }
    g_clear_error(&err);

    f = fopen(preempty, "w");
    CHECK(f != NULL, "write empty SGIE preprocess config");
    if (f) {
        fputs("[property]\nprocess-on-frame=0\nnetwork-input-shape=1;3;8;8\n"
              "target-unique-ids=3\n",
              f);
        fclose(f);
    }
    f = fopen(inferempty, "w");
    CHECK(f != NULL, "write empty SGIE nvinfer config");
    if (f) {
        fprintf(f,
                "[property]\nonnx-file=%s\nbatch-size=1\nnetwork-mode=0\n"
                "network-type=100\nprocess-mode=2\ninfer-dims=3;8;8\n"
                "gie-unique-id=3\ninput-tensor-from-meta=1\n",
                model);
        fclose(f);
    }
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=1 ! "
             "video/x-raw,format=RGBA,width=8,height=8,framerate=1/1 ! "
             "nvdspreprocess config-file=%s ! nvinfer config-file-path=%s ! "
             "fakesink sync=false",
             preempty, inferempty);
    before = nvinfer_engine_preprocess_provider_runs();
    expect_pipeline_eos(launch, "empty SGIE selection continues to EOS");
    CHECK(nvinfer_engine_preprocess_provider_runs() == before,
          "empty SGIE selection does not run the provider");
    chdir(olddir);
    return fail ? 1 : 0;
}
