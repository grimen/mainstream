/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * Observe the unmodified bodypose app: skeleton lines already attached before
 * nvdsosd, and the pose copied into NvDsEventMsgMeta for the broker.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <stdio.h>

#include <gst/gst.h>

#include "gstnvdsmeta.h"
#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"

typedef GstElement *(*FactoryMake)(const gchar *factoryname, const gchar *name);

static GstPadProbeReturn
osd_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user_data)
{
    GstBuffer *buf;
    NvDsBatchMeta *batch;
    NvDsMetaList *frame_list;

    (void)pad;
    (void)user_data;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (frame_list = batch->frame_meta_list; frame_list; frame_list = frame_list->next) {
        NvDsFrameMeta *frame = (NvDsFrameMeta *)frame_list->data;
        NvDisplayMetaList *display_list;
        NvDsUserMetaList *user_list;
        guint lines = 0;

        if (!frame)
            continue;
        for (display_list = frame->display_meta_list; display_list; display_list = display_list->next) {
            NvDsDisplayMeta *display = (NvDsDisplayMeta *)display_list->data;
            if (display)
                lines += display->num_lines;
        }
        fprintf(stdout, "ISSUE464_SKELETON frame=%d lines=%u\n", frame->frame_num, lines);
        for (user_list = frame->frame_user_meta_list; user_list; user_list = user_list->next) {
            NvDsUserMeta *user_meta = (NvDsUserMeta *)user_list->data;
            NvDsEventMsgMeta *msg;
            int joint;

            if (!user_meta || user_meta->base_meta.meta_type != NVDS_EVENT_MSG_META)
                continue;
            msg = (NvDsEventMsgMeta *)user_meta->user_meta_data;
            if (!msg || !msg->pose.joints || msg->pose.num_joints <= 0)
                continue;
            fprintf(stdout, "ISSUE464_BROKER frame=%d object_id=%llu n=%d pose3d=", msg->frameId,
                    (unsigned long long)msg->trackingId, msg->pose.num_joints);
            for (joint = 0; joint < msg->pose.num_joints; joint++) {
                NvDsJoint *point = &msg->pose.joints[joint];
                fprintf(stdout, "%s%.6f,%.6f,%.6f,%.6f", joint ? "," : "", point->x, point->y, point->z,
                        point->confidence);
            }
            fprintf(stdout, "\n");
        }
        fflush(stdout);
    }
    return GST_PAD_PROBE_OK;
}

GstElement *gst_element_factory_make(const gchar *factoryname, const gchar *name)
{
    static FactoryMake real_make;
    GstElement *element;

    if (!real_make)
        real_make = (FactoryMake)dlsym(RTLD_NEXT, "gst_element_factory_make");
    element = real_make(factoryname, name);
    if (element && g_strcmp0(factoryname, "nvdsosd") == 0) {
        GstPad *sink = gst_element_get_static_pad(element, "sink");
        if (sink) {
            gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, osd_probe, NULL, NULL);
            gst_object_unref(sink);
        }
    }
    return element;
}
