/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* End-to-end marker for the UCX sample's nvdsmetainsert/extract path (#441). */
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "gstnvdsmeta.h"
#include "gstnvdsseimeta.h"
#include "nvdsmeta.h"
#include "meta_serialize.h"

static void record(const char *kind, guint frame, gboolean marker)
{
    const char *path = g_getenv("MAINSTREAM_UCX_META_LOG");
    FILE *f = path ? fopen(path, "a") : NULL;
    if (f) {
        fprintf(f, "%s %u %d\n", kind, frame, marker ? 1 : 0);
        fclose(f);
    }
}

void serialize_data(GstBuffer *buf)
{
    if (g_getenv("MAINSTREAM_UCX_AUDIO_META")) {
        GstVideoSEIMeta *meta = gst_buffer_add_video_sei_meta(buf);
        if (meta) {
            meta->sei_metadata_ptr = g_memdup2("A441", 4);
            meta->sei_metadata_size = 4;
            meta->sei_metadata_type = (guint)GST_USER_SEI_META;
        }
        record("audio-insert", 0, meta != NULL);
        return;
    }
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    NvDsMetaList *node;
    if (batch) {
        for (node = batch->frame_meta_list; node; node = node->next) {
            NvDsFrameMeta *frame = node->data;
            NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
            obj->class_id = 7;
            obj->confidence = 0.75f;
            g_strlcpy(obj->obj_label, "ucx-contract", sizeof(obj->obj_label));
            nvds_add_obj_meta_to_frame(frame, obj, NULL);
            record("insert", frame->frame_num, TRUE);
        }
    }
    nvds_meta_serialize_builtin(buf);
}

void deserialize_data(GstBuffer *buf)
{
    NvDsBatchMeta *batch;
    if (g_getenv("MAINSTREAM_UCX_AUDIO_META")) {
        GstVideoSEIMeta *meta = gst_buffer_get_video_sei_meta(buf);
        gboolean valid = meta && meta->sei_metadata_size == 4 && meta->sei_metadata_ptr &&
                         memcmp(meta->sei_metadata_ptr, "A441", 4) == 0;
        record("audio-extract", 0, valid);
        return;
    }
    NvDsMetaList *frame_node;
    nvds_meta_deserialize_builtin(buf);
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch) {
        record("extract", 0, FALSE);
        return;
    }
    for (frame_node = batch->frame_meta_list; frame_node; frame_node = frame_node->next) {
        NvDsFrameMeta *frame = frame_node->data;
        NvDsMetaList *object_node;
        gboolean found = FALSE;
        for (object_node = frame->obj_meta_list; object_node; object_node = object_node->next) {
            NvDsObjectMeta *obj = object_node->data;
            if (obj->class_id == 7 && strcmp(obj->obj_label, "ucx-contract") == 0 &&
                obj->confidence > 0.74f && obj->confidence < 0.76f)
                found = TRUE;
        }
        record("extract", frame->frame_num, found);
    }
}
