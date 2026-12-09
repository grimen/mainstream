// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include <dlfcn.h>
#include <gst/gst.h>
#include <gstnvdsmeta.h>
#include <nvdsmeta.h>
#include <stdio.h>
#include <string.h>

static GstPadProbeReturn observe_frame(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch;
    NvDsMetaList *frame;

    (void)pad;
    (void)data;
    if (!buffer)
        return GST_PAD_PROBE_OK;
    batch = gst_buffer_get_nvds_batch_meta(buffer);
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (frame = batch->frame_meta_list; frame; frame = frame->next) {
        NvDsFrameMeta *meta = frame->data;
        guint objects = g_list_length(meta->obj_meta_list);
        printf("SDK_APPS_TEST3 frame=%d source=%u objects=%u\n", meta->frame_num, meta->source_id,
               objects);
    }
    fflush(stdout);
    return GST_PAD_PROBE_OK;
}

gulong gst_pad_add_probe(GstPad *pad, GstPadProbeType mask, GstPadProbeCallback callback,
                         gpointer user_data, GDestroyNotify notify)
{
    static gulong (*real_add_probe)(GstPad *, GstPadProbeType, GstPadProbeCallback, gpointer,
                                    GDestroyNotify);
    GstElement *parent;
    GstElementFactory *factory;
    gulong id;

    if (!real_add_probe)
        real_add_probe = dlsym(RTLD_NEXT, "gst_pad_add_probe");
    if (!real_add_probe)
        return 0;
    parent = gst_pad_get_parent_element(pad);
    factory = parent ? gst_element_get_factory(parent) : NULL;
    if (factory &&
        strcmp(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), "nvinfer") == 0 &&
        (mask & GST_PAD_PROBE_TYPE_BUFFER))
        real_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, observe_frame, NULL, NULL);
    if (parent)
        gst_object_unref(parent);
    id = real_add_probe(pad, mask, callback, user_data, notify);
    return id;
}
