/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 *
 * GStreamer stand-ins for a CPU run of the unchanged 3D action recognition
 * app. "smactionmeta" plays nvstreammux + nvdspreprocess + the classifier:
 * it attaches a one-frame NvDsBatchMeta whose batch user meta is an
 * NVDS_PREPROCESS_BATCH_META (nvdspreprocess_meta.h) with one ROI carrying
 * classifier labels. "smactioncheck" prints each distinct display text the
 * app's probe attached, so the runner can read the labels back. */
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>

#include <cstdio>
#include <cstring>
#include <set>
#include <string>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "nvdspreprocess_meta.h"
#include "gst_test_stub.h"

namespace {

struct Roi {
    GstNvDsPreProcessBatchMeta batch;
    NvDsClassifierMeta classifier;
    NvDsLabelInfo labels[2];
};

void release_preprocess(gpointer data, gpointer)
{
    auto *user = static_cast<NvDsUserMeta *>(data);
    auto *roi = static_cast<Roi *>(user->user_meta_data);
    if (!roi)
        return;
    g_list_free(roi->classifier.label_info_list);
    for (auto &meta : roi->batch.roi_vector)
        g_list_free(meta.classifier_meta_list);
    delete roi;
    user->user_meta_data = nullptr;
}

GstFlowReturn attach_meta(GstBaseTransform *, GstBuffer *buffer)
{
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_id = 0;
    nvds_add_frame_meta_to_batch(batch, frame);

    auto *roi = new Roi();
    std::strcpy(roi->labels[0].result_label, "walk");
    roi->labels[1].pResult_label = const_cast<gchar *>("ride_bike");
    roi->classifier.num_labels = 2;
    roi->classifier.label_info_list = g_list_append(nullptr, &roi->labels[0]);
    roi->classifier.label_info_list =
        g_list_append(roi->classifier.label_info_list, &roi->labels[1]);
    NvDsRoiMeta meta{};
    meta.roi.left = 4;
    meta.roi.top = 4;
    meta.roi.width = 16;
    meta.roi.height = 16;
    meta.frame_meta = frame;
    meta.classifier_meta_list = g_list_append(nullptr, &roi->classifier);
    roi->batch.roi_vector.push_back(meta);

    NvDsUserMeta *user = nvds_acquire_user_meta_from_pool(batch);
    user->user_meta_data = roi;
    user->base_meta.meta_type = NVDS_PREPROCESS_BATCH_META;
    user->base_meta.release_func = release_preprocess;
    nvds_add_user_meta_to_batch(batch, user);

    NvDsMeta *gst_meta = gst_buffer_add_nvds_meta(buffer, batch, nullptr, nvds_batch_meta_copy_func,
                                                  nvds_batch_meta_release_func);
    gst_meta->meta_type = NVDS_BATCH_GST_META;
    return GST_FLOW_OK;
}

std::set<std::string> g_seen;

GstFlowReturn check_meta(GstBaseTransform *, GstBuffer *buffer)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buffer);
    for (NvDsFrameMetaList *f = batch ? batch->frame_meta_list : nullptr; f; f = f->next) {
        auto *frame = static_cast<NvDsFrameMeta *>(f->data);
        for (NvDisplayMetaList *d = frame->display_meta_list; d; d = d->next) {
            auto *display = static_cast<NvDsDisplayMeta *>(d->data);
            for (guint i = 0; i < display->num_labels; ++i) {
                const char *text = display->text_params[i].display_text;
                if (text && std::strncmp(text, "Label: ", 7) == 0 && g_seen.insert(text).second)
                    std::printf("display text: %s\n", text);
            }
        }
    }
    std::fflush(stdout);
    return GST_FLOW_OK;
}

GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

void base_class_init(GstBaseTransformClass *klass, const char *name,
                     GstFlowReturn (*fn)(GstBaseTransform *, GstBuffer *))
{
    GstElementClass *element = GST_ELEMENT_CLASS(klass);
    gst_element_class_add_static_pad_template(element, &sink_template);
    gst_element_class_add_static_pad_template(element, &src_template);
    gst_element_class_set_static_metadata(element, name, "Filter", "test stand-in", "mainstream");
    klass->transform_ip = fn;
}

}  // namespace

struct SmActionMeta {
    GstBaseTransform parent;
};
struct SmActionMetaClass {
    GstBaseTransformClass parent_class;
};
G_DEFINE_TYPE(SmActionMeta, sm_action_meta, GST_TYPE_BASE_TRANSFORM)
static void sm_action_meta_init(SmActionMeta *self)
{
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
}
static void sm_action_meta_class_init(SmActionMetaClass *klass)
{
    base_class_init(GST_BASE_TRANSFORM_CLASS(klass), "Action meta stand-in", attach_meta);
}

struct SmActionCheck {
    GstBaseTransform parent;
};
struct SmActionCheckClass {
    GstBaseTransformClass parent_class;
};
G_DEFINE_TYPE(SmActionCheck, sm_action_check, GST_TYPE_BASE_TRANSFORM)
static void sm_action_check_init(SmActionCheck *self)
{
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
}
static void sm_action_check_class_init(SmActionCheckClass *klass)
{
    base_class_init(GST_BASE_TRANSFORM_CLASS(klass), "Action display check", check_meta);
}

static gboolean plugin_init(GstPlugin *plugin)
{
    if (!mainstream_gst_test_stub_enabled())
        return TRUE;
    return gst_element_register(plugin, "smactionmeta", GST_RANK_NONE, sm_action_meta_get_type()) &&
           gst_element_register(plugin, "smactioncheck", GST_RANK_NONE, sm_action_check_get_type());
}

#define PACKAGE "mainstream-tests"
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, smactionstandin,
                  "Service Maker action app stand-ins", plugin_init, "0.1", "LGPL", PACKAGE,
                  "https://github.com/grimen/mainstream")
