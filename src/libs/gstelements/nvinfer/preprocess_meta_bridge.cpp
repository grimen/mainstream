/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "preprocess_meta_bridge.h"

#include "nvdspreprocess_meta.h"
#include "nvinfer_preproc_hip.h"

#include <cmath>
#include <limits.h>
#include <stdint.h>

static NvDsFrameMeta *resolve_frame(NvDsBatchMeta *batch, const NvDsRoiMeta &roi)
{
    if (!roi.frame_meta)
        return NULL;
    for (GList *l = batch->frame_meta_list; l; l = l->next) {
        auto *frame = (NvDsFrameMeta *)l->data;
        if (frame == roi.frame_meta || (frame && frame->source_id == roi.frame_meta->source_id &&
                                        frame->batch_id == roi.frame_meta->batch_id))
            return frame;
    }
    return NULL;
}

static NvDsObjectMeta *resolve_object(NvDsFrameMeta *frame, const NvDsRoiMeta &roi)
{
    if (!roi.object_meta)
        return NULL;
    for (GList *l = frame->obj_meta_list; l; l = l->next) {
        auto *object = (NvDsObjectMeta *)l->data;
        if (object == roi.object_meta)
            return object;
    }
    NvDsObjectMeta *match = NULL;
    for (GList *l = frame->obj_meta_list; l; l = l->next) {
        auto *object = (NvDsObjectMeta *)l->data;
        if (object && object->unique_component_id == roi.object_meta->unique_component_id &&
            object->class_id == roi.object_meta->class_id &&
            object->object_id == roi.object_meta->object_id &&
            object->rect_params.left == roi.object_meta->rect_params.left &&
            object->rect_params.top == roi.object_meta->rect_params.top &&
            object->rect_params.width == roi.object_meta->rect_params.width &&
            object->rect_params.height == roi.object_meta->rect_params.height) {
            if (match)
                return NULL; /* copied metadata has ambiguous untracked identity */
            match = object;
        }
    }
    return match;
}

int nvinfer_preprocess_meta_foreach(NvDsBatchMeta *batch, guint unique_id, guint order,
                                    NvInferPreprocessConsume consume, gpointer user, gchar **error)
{
    if (!batch || !consume || order > 1) {
        if (error)
            *error = g_strdup("invalid tensor-meta consumer arguments or custom layout");
        return -1;
    }
    int consumed = 0;
    for (GList *l = batch->batch_user_meta_list; l; l = l->next) {
        auto *um = (NvDsUserMeta *)l->data;
        if (!um || um->base_meta.meta_type != NVDS_PREPROCESS_BATCH_META)
            continue;
        auto *pm = (GstNvDsPreProcessBatchMeta *)um->user_meta_data;
        if (!pm) {
            if (error)
                *error = g_strdup("preprocess batch metadata has no payload");
            return -1;
        }
        if (!pm->target_unique_ids.empty()) {
            bool target = false;
            for (guint64 id : pm->target_unique_ids)
                target |= id == unique_id;
            if (!target)
                continue;
        }
        auto *tm = pm->tensor_meta;
        /* DS gstnvinfer.cpp: a batch meta without a tensor (the custom
         * library did not prepare one for this batch) is skipped. */
        if (!tm)
            continue;
        const int rank = (int)tm->tensor_shape.size();
        if (!tm->raw_tensor_buffer || tm->data_type != NvDsDataType_FP32 ||
            (rank != 4 && !(rank == 5 && order == 0))) {
            if (error)
                *error = g_strdup("preprocess tensor must be contiguous FP32 with four dimensions");
            return -1;
        }
        int n = tm->tensor_shape[0];
        int seq = 0;
        int c, h, w;
        if (rank == 5) {
            c = tm->tensor_shape[1];
            seq = tm->tensor_shape[2];
            h = tm->tensor_shape[3];
            w = tm->tensor_shape[4];
        }
        else {
            c = tm->tensor_shape[order == 0 ? 1 : 3];
            h = tm->tensor_shape[order == 0 ? 2 : 1];
            w = tm->tensor_shape[order == 0 ? 3 : 2];
        }
        uint64_t plane = 0;
        if (n <= 0 || c <= 0 || h <= 0 || w <= 0 || (seq == 0 && rank == 5) || seq < 0 ||
            (size_t)n != pm->roi_vector.size() || (uint64_t)c > UINT64_MAX / (uint64_t)h ||
            (uint64_t)c * (uint64_t)h > UINT64_MAX / (uint64_t)w)
            plane = UINT64_MAX;
        else
            plane = (uint64_t)c * (uint64_t)h * (uint64_t)w;
        if (seq > 0 && (plane == UINT64_MAX || plane > UINT64_MAX / (uint64_t)seq))
            plane = UINT64_MAX;
        else if (seq > 0)
            plane *= (uint64_t)seq;
        if (plane == UINT64_MAX || plane > UINT64_MAX / (uint64_t)n / sizeof(float) ||
            tm->buffer_size != plane * (uint64_t)n * sizeof(float)) {
            if (error)
                *error = g_strdup("preprocess tensor shape, ROI count, or byte size is invalid");
            return -1;
        }
        int pointer_gpu = -1;
        int device = nvinfer_preproc_hip_pointer_device(tm->raw_tensor_buffer, &pointer_gpu);
        if (device < 0 || (device && (guint)pointer_gpu != tm->gpu_id)) {
            if (error)
                *error = g_strdup("preprocess tensor memory does not match gpu-id");
            return -1;
        }
        const size_t stride = (size_t)plane;
        for (int i = 0; i < n; i++) {
            const NvDsRoiMeta &roi = pm->roi_vector[(size_t)i];
            if (!std::isfinite(roi.roi.left) || !std::isfinite(roi.roi.top) ||
                !std::isfinite(roi.roi.width) || !std::isfinite(roi.roi.height) ||
                roi.roi.width <= 0.f || roi.roi.height <= 0.f ||
                !std::isfinite(roi.scale_ratio_x) || !std::isfinite(roi.scale_ratio_y) ||
                roi.scale_ratio_x <= 0.0 || roi.scale_ratio_y <= 0.0 ||
                !std::isfinite(roi.offset_left) || !std::isfinite(roi.offset_top)) {
                if (error)
                    *error = g_strdup("preprocess ROI geometry is invalid");
                return -1;
            }
            NvDsFrameMeta *frame = resolve_frame(batch, roi);
            NvDsObjectMeta *object = frame ? resolve_object(frame, roi) : NULL;
            if (!frame || (roi.object_meta && !object)) {
                if (error)
                    *error = g_strdup("preprocess ROI frame or object identity is absent");
                return -1;
            }
            NvInferPreprocessUnit unit = {};
            unit.tensor = (const float *)tm->raw_tensor_buffer + (size_t)i * stride;
            unit.channels = c;
            unit.height = h;
            unit.width = w;
            unit.sequence = seq;
            unit.device = device;
            unit.gpu_id = tm->gpu_id;
            unit.frame = frame;
            unit.object = object;
            unit.roi = roi;
            unit.roi_live = seq > 0 ? &pm->roi_vector[(size_t)i] : NULL;
            unit.tensor_name = tm->tensor_name.c_str();
            unit.batch_n = n;
            unit.shape_len = (int)tm->tensor_shape.size();
            if (unit.shape_len > 8)
                unit.shape_len = 8;
            for (int s = 0; s < unit.shape_len; s++)
                unit.shape[s] = tm->tensor_shape[(size_t)s];
            if (!consume(&unit, user)) {
                if (error)
                    *error = g_strdup("preprocess tensor inference failed");
                return -1;
            }
            consumed++;
        }
    }
    return consumed;
}
