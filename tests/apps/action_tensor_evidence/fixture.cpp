// SPDX-FileCopyrightText: Copyright (c) 2026 mainstream contributors
// SPDX-License-Identifier: Apache-2.0
// CPU-only GStreamer fixture for the passive probe. It emits no acceptance JSON.
#include <gst/app/gstappsrc.h>
#include <gst/gst.h>
#include <gstnvdsmeta.h>
#include <nvdspreprocess_meta.h>

#include <array>
#include <cstring>

namespace {
NvDsBatchMeta batch{};
NvDsUserMeta user{};
NvDsPreProcessTensorMeta tensor{};
GstNvDsPreProcessBatchMeta preprocess{};
std::array<NvDsFrameMeta, 4> frames{};
std::array<NvDsClassifierMeta, 4> classifiers{};
std::array<NvDsLabelInfo, 4> labels{};

GstPadProbeReturn ordinary_probe(GstPad *, GstPadProbeInfo *, gpointer)
{
    return GST_PAD_PROBE_OK;
}

gboolean bus_callback(GstBus *, GstMessage *message, gpointer data)
{
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS ||
        GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
        g_main_loop_quit(static_cast<GMainLoop *>(data));
    }
    return TRUE;
}

gboolean timeout_callback(gpointer data)
{
    g_main_loop_quit(static_cast<GMainLoop *>(data));
    return G_SOURCE_REMOVE;
}
}  // namespace

extern "C" NvDsBatchMeta *gst_buffer_get_nvds_batch_meta(GstBuffer *)
{
    return &batch;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    tensor.tensor_shape = {4, 3, 32, 224, 224};
    tensor.gpu_id = 0;
    preprocess.tensor_meta = &tensor;
    for (unsigned i = 0; i < 4; ++i) {
        frames[i].source_id = i;
        frames[i].frame_num = 31;
        std::strcpy(labels[i].result_label, "walk");
        classifiers[i].label_info_list = g_list_append(nullptr, &labels[i]);
        NvDsRoiMeta roi{};
        roi.frame_meta = &frames[i];
        roi.classifier_meta_list = g_list_append(nullptr, &classifiers[i]);
        preprocess.roi_vector.push_back(roi);
    }
    user.base_meta.meta_type = NVDS_PREPROCESS_BATCH_META;
    user.user_meta_data = &preprocess;
    batch.batch_user_meta_list = g_list_append(nullptr, &user);

    GError *error = nullptr;
    GstElement *pipeline = gst_parse_launch(
        "appsrc name=source ! identity name=primary-nvinference-engine ! fakesink", &error);
    if (!pipeline || error)
        return 2;
    GstElement *source = gst_bin_get_by_name(GST_BIN(pipeline), "source");
    GstElement *infer = gst_bin_get_by_name(GST_BIN(pipeline), "primary-nvinference-engine");
    GstCaps *caps = gst_caps_from_string("video/x-raw(memory:NVMM),format=NV12");
    g_object_set(source, "caps", caps, "format", GST_FORMAT_TIME, nullptr);
    gst_caps_unref(caps);

    GstPad *pad = gst_element_get_static_pad(infer, "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, ordinary_probe, nullptr, nullptr);
    gst_object_unref(pad);

    GMainLoop *loop = g_main_loop_new(nullptr, FALSE);
    GstBus *bus = gst_element_get_bus(pipeline);
    guint watch = gst_bus_add_watch(bus, bus_callback, loop);
    gst_object_unref(bus);
    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    GstBuffer *buffer = gst_buffer_new_allocate(nullptr, 16, nullptr);
    if (gst_app_src_push_buffer(GST_APP_SRC(source), buffer) != GST_FLOW_OK)
        return 3;
    gst_app_src_end_of_stream(GST_APP_SRC(source));
    guint timeout = g_timeout_add_seconds(5, timeout_callback, loop);
    g_main_loop_run(loop);
    if (g_main_context_find_source_by_id(nullptr, timeout))
        g_source_remove(timeout);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    g_source_remove(watch);
    g_main_loop_unref(loop);
    gst_object_unref(source);
    gst_object_unref(infer);
    gst_object_unref(pipeline);
    return 0;
}
