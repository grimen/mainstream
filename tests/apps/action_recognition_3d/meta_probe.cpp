/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * Observe the action app at nvinfer's src pad: every frame, the 5D preprocess
 * tensor, and each ROI classifier label.
 * _GNU_SOURCE is already set on the compile line so RTLD_NEXT is visible.
 */
#include <dlfcn.h>
#include <stdio.h>

#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "nvdspreprocess_meta.h"

typedef GstElement *(*FactoryMake)(const gchar *factoryname, const gchar *name);

static void
print_frames(NvDsBatchMeta *batch)
{
    for (NvDsMetaList *frame_list = batch->frame_meta_list; frame_list; frame_list = frame_list->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)frame_list->data;
        if (!frame)
            continue;
        fprintf(stdout, "ACTION_RECOGNITION_3D_FRAME source=%u frame=%d\n", frame->source_id, frame->frame_num);
    }
}

static void
print_tensor(GstNvDsPreProcessBatchMeta *preprocess)
{
    NvDsPreProcessTensorMeta *tensor;
    gint frame = -1;
    int rank;
    int i;

    if (!preprocess || !preprocess->tensor_meta)
        return;
    tensor = preprocess->tensor_meta;
    rank = (int)tensor->tensor_shape.size();
    for (const NvDsRoiMeta &roi : preprocess->roi_vector) {
        if (!roi.frame_meta)
            continue;
        if (frame < 0 || roi.frame_meta->frame_num < frame)
            frame = roi.frame_meta->frame_num;
    }
    fprintf(stdout, "ACTION_RECOGNITION_3D_TENSOR frame=%d rank=%d shape=", frame, rank);
    for (i = 0; i < rank; i++)
        fprintf(stdout, "%s%d", i ? "," : "", tensor->tensor_shape[(size_t)i]);
    fprintf(stdout, " name=%s\n", tensor->tensor_name.c_str());
    for (const NvDsRoiMeta &roi : preprocess->roi_vector) {
        guint source = roi.frame_meta ? roi.frame_meta->source_id : 0;
        gint roi_frame = roi.frame_meta ? roi.frame_meta->frame_num : -1;
        for (GList *clist = roi.classifier_meta_list; clist; clist = clist->next) {
            NvDsClassifierMeta *classifier = (NvDsClassifierMeta *)clist->data;
            if (!classifier)
                continue;
            for (GList *labels = classifier->label_info_list; labels; labels = labels->next) {
                NvDsLabelInfo *label = (NvDsLabelInfo *)labels->data;
                const char *text;
                if (!label)
                    continue;
                text = label->pResult_label && label->pResult_label[0] ? label->pResult_label
                                                                        : label->result_label;
                fprintf(stdout, "ACTION_RECOGNITION_3D_LABEL source=%u frame=%d label=%s\n", source, roi_frame,
                        text ? text : "");
            }
        }
    }
}

static GstPadProbeReturn
nvinfer_src_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    GstBuffer *buf;
    NvDsBatchMeta *batch;

    (void)pad;
    (void)user_data;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    print_frames(batch);
    for (NvDsUserMetaList *user_list = batch->batch_user_meta_list; user_list;
         user_list = user_list->next) {
        NvDsUserMeta *user_meta = (NvDsUserMeta *)user_list->data;
        if (!user_meta || user_meta->base_meta.meta_type != NVDS_PREPROCESS_BATCH_META)
            continue;
        print_tensor((GstNvDsPreProcessBatchMeta *)user_meta->user_meta_data);
    }
    fflush(stdout);
    return GST_PAD_PROBE_OK;
}

extern "C" GstElement *gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    static FactoryMake real_make;
    GstElement *element;

    if (!real_make)
        real_make = (FactoryMake)dlsym(RTLD_NEXT, "gst_element_factory_make");
    element = real_make ? real_make(factoryname, name) : NULL;
    if (element && g_strcmp0(factoryname, "nvinfer") == 0) {
        GstPad *src = gst_element_get_static_pad(element, "src");
        if (src) {
            gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, nvinfer_src_probe, NULL, NULL);
            gst_object_unref(src);
        }
    }
    return element;
}
