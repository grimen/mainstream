/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* #428: event-message fields used by the Apache-2.0 deepstream-test4 app.
 * Layouts come from includes/nvdsmeta_schema.h; this is original glue, not
 * a copy of the upstream pybind11 bindings. */
#include <stdbool.h>
#include "nvdsmeta.h"
#include "gstnvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "nvds_tracker_meta.h"
#include "nvds_opticalflow_meta.h"
#include "nvds_latency_meta.h"
#include "gstnvdsinfer.h"

#include <stddef.h>
#include <string.h>

typedef struct {
    const char *structure;
    const char *field;
    size_t offset;
} SchemaField;

/* #446: public custom-binding sample payload, owned by NvDsUserMeta. */
typedef struct {
    int structId;
    char *message;
    int sampleInt;
} CustomDataStruct;

#define FIELD(T, F) {#T, #F, offsetof(T, F)}
static const SchemaField schema_fields[] = {
    FIELD(NvDsEventMsgMeta, type), FIELD(NvDsEventMsgMeta, objType),
    FIELD(NvDsEventMsgMeta, bbox), FIELD(NvDsEventMsgMeta, objClassId),
    FIELD(NvDsEventMsgMeta, sensorId), FIELD(NvDsEventMsgMeta, moduleId),
    FIELD(NvDsEventMsgMeta, placeId), FIELD(NvDsEventMsgMeta, componentId),
    FIELD(NvDsEventMsgMeta, frameId), FIELD(NvDsEventMsgMeta, confidence),
    FIELD(NvDsEventMsgMeta, trackingId), FIELD(NvDsEventMsgMeta, ts),
    FIELD(NvDsEventMsgMeta, objectId), FIELD(NvDsEventMsgMeta, sensorStr),
    FIELD(NvDsEventMsgMeta, otherAttrs), FIELD(NvDsEventMsgMeta, videoPath),
    FIELD(NvDsEventMsgMeta, extMsg), FIELD(NvDsEventMsgMeta, extMsgSize),
    FIELD(NvDsVehicleObject, type), FIELD(NvDsVehicleObject, make),
    FIELD(NvDsVehicleObject, model), FIELD(NvDsVehicleObject, color),
    FIELD(NvDsVehicleObject, region), FIELD(NvDsVehicleObject, license),
    FIELD(NvDsPersonObject, gender), FIELD(NvDsPersonObject, hair),
    FIELD(NvDsPersonObject, cap), FIELD(NvDsPersonObject, apparel),
    FIELD(NvDsPersonObject, age),
    FIELD(CustomDataStruct, structId), FIELD(CustomDataStruct, message),
    FIELD(CustomDataStruct, sampleInt),
    FIELD(NvDsTargetMiscDataBatch, numFilled),
    FIELD(NvDsTargetMiscDataStream, streamID),
    FIELD(NvDsTargetMiscDataStream, surfaceStreamID),
    FIELD(NvDsTargetMiscDataStream, numFilled),
    FIELD(NvDsTargetMiscDataObject, numObj),
    FIELD(NvDsTargetMiscDataObject, uniqueId),
    FIELD(NvDsTargetMiscDataObject, classId),
    FIELD(NvDsTargetMiscDataObject, objLabel),
    FIELD(NvDsTargetMiscDataFrame, frameNum),
    FIELD(NvDsTargetMiscDataFrame, confidence),
    FIELD(NvDsTargetMiscDataFrame, age),
    FIELD(NvDsOpticalFlowMeta, rows), FIELD(NvDsOpticalFlowMeta, cols),
    FIELD(NvDsOpticalFlowMeta, mv_size), FIELD(NvDsOpticalFlowMeta, frame_num),
};

long schema_field_offset(const char *structure, const char *field)
{
    if (!structure || !field)
        return -1;
    for (size_t i = 0; i < G_N_ELEMENTS(schema_fields); i++)
        if (!strcmp(schema_fields[i].structure, structure) &&
            !strcmp(schema_fields[i].field, field))
            return (long)schema_fields[i].offset;
    return -1;
}

long schema_struct_size(const char *structure)
{
    if (!structure)
        return -1;
    if (!strcmp(structure, "NvDsRect")) return sizeof(NvDsRect);
    if (!strcmp(structure, "NvDsEventMsgMeta")) return sizeof(NvDsEventMsgMeta);
    if (!strcmp(structure, "NvDsVehicleObject")) return sizeof(NvDsVehicleObject);
    if (!strcmp(structure, "NvDsPersonObject")) return sizeof(NvDsPersonObject);
    if (!strcmp(structure, "CustomDataStruct")) return sizeof(CustomDataStruct);
    if (!strcmp(structure, "NvDsTargetMiscDataBatch")) return sizeof(NvDsTargetMiscDataBatch);
    if (!strcmp(structure, "NvDsTargetMiscDataStream")) return sizeof(NvDsTargetMiscDataStream);
    if (!strcmp(structure, "NvDsTargetMiscDataObject")) return sizeof(NvDsTargetMiscDataObject);
    if (!strcmp(structure, "NvDsTargetMiscDataFrame")) return sizeof(NvDsTargetMiscDataFrame);
    if (!strcmp(structure, "NvDsOpticalFlowMeta")) return sizeof(NvDsOpticalFlowMeta);
    return -1;
}

void schema_replace_string(char **slot, const char *value)
{
    if (!slot)
        return;
    g_free(*slot);
    *slot = value ? g_strdup(value) : NULL;
}

static NvDsVehicleObject *copy_vehicle(const NvDsVehicleObject *src)
{
    if (!src) return NULL;
    NvDsVehicleObject *dst = g_new0(NvDsVehicleObject, 1);
    dst->type = g_strdup(src->type);
    dst->make = g_strdup(src->make);
    dst->model = g_strdup(src->model);
    dst->color = g_strdup(src->color);
    dst->region = g_strdup(src->region);
    dst->license = g_strdup(src->license);
    return dst;
}

static NvDsPersonObject *copy_person(const NvDsPersonObject *src)
{
    if (!src) return NULL;
    NvDsPersonObject *dst = g_new0(NvDsPersonObject, 1);
    dst->gender = g_strdup(src->gender);
    dst->hair = g_strdup(src->hair);
    dst->cap = g_strdup(src->cap);
    dst->apparel = g_strdup(src->apparel);
    dst->age = src->age;
    return dst;
}

static void free_vehicle(NvDsVehicleObject *obj)
{
    if (!obj) return;
    g_free(obj->type); g_free(obj->make); g_free(obj->model);
    g_free(obj->color); g_free(obj->region); g_free(obj->license);
    g_free(obj);
}

static void free_person(NvDsPersonObject *obj)
{
    if (!obj) return;
    g_free(obj->gender); g_free(obj->hair);
    g_free(obj->cap); g_free(obj->apparel);
    g_free(obj);
}

static gpointer schema_event_copy(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *user = data;
    const NvDsEventMsgMeta *src = user ? user->user_meta_data : NULL;
    if (!src) return NULL;
    NvDsEventMsgMeta *dst = g_new0(NvDsEventMsgMeta, 1);
    dst->type = src->type; dst->objType = src->objType;
    dst->bbox = src->bbox; dst->location = src->location;
    dst->coordinate = src->coordinate;
    dst->objClassId = src->objClassId; dst->sensorId = src->sensorId;
    dst->moduleId = src->moduleId; dst->placeId = src->placeId;
    dst->componentId = src->componentId; dst->frameId = src->frameId;
    dst->confidence = src->confidence; dst->trackingId = src->trackingId;
    dst->ts = g_strdup(src->ts); dst->objectId = g_strdup(src->objectId);
    dst->sensorStr = g_strdup(src->sensorStr);
    dst->otherAttrs = g_strdup(src->otherAttrs);
    dst->videoPath = g_strdup(src->videoPath);
    if (src->extMsg && src->objType == NVDS_OBJECT_TYPE_VEHICLE) {
        dst->extMsg = copy_vehicle(src->extMsg);
        dst->extMsgSize = sizeof(NvDsVehicleObject);
    } else if (src->extMsg && src->objType == NVDS_OBJECT_TYPE_PERSON) {
        dst->extMsg = copy_person(src->extMsg);
        dst->extMsgSize = sizeof(NvDsPersonObject);
    }
    return dst;
}

static void schema_event_release(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *user = data;
    NvDsEventMsgMeta *msg = user ? user->user_meta_data : NULL;
    if (!msg) return;
    g_free(msg->ts); g_free(msg->objectId); g_free(msg->sensorStr);
    g_free(msg->otherAttrs); g_free(msg->videoPath);
    if (msg->objType == NVDS_OBJECT_TYPE_VEHICLE)
        free_vehicle(msg->extMsg);
    else if (msg->objType == NVDS_OBJECT_TYPE_PERSON)
        free_person(msg->extMsg);
    g_free(msg);
    user->user_meta_data = NULL;
}

NvDsEventMsgMeta *schema_alloc_event_msg_meta(NvDsUserMeta *user)
{
    if (!user || user->user_meta_data) return NULL;
    NvDsEventMsgMeta *msg = g_new0(NvDsEventMsgMeta, 1);
    user->user_meta_data = msg;
    user->base_meta.copy_func = schema_event_copy;
    user->base_meta.release_func = schema_event_release;
    return msg;
}

NvDsVehicleObject *schema_alloc_vehicle_object(void)
{
    return g_new0(NvDsVehicleObject, 1);
}

NvDsPersonObject *schema_alloc_person_object(void)
{
    return g_new0(NvDsPersonObject, 1);
}

static gpointer schema_custom_copy(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *user = data;
    const CustomDataStruct *src = user ? user->user_meta_data : NULL;
    if (!src) return NULL;
    CustomDataStruct *dst = g_new0(CustomDataStruct, 1);
    dst->structId = src->structId;
    dst->sampleInt = src->sampleInt;
    dst->message = g_strdup(src->message);
    return dst;
}

static void schema_custom_release(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *user = data;
    CustomDataStruct *payload = user ? user->user_meta_data : NULL;
    if (!payload) return;
    g_free(payload->message);
    g_free(payload);
    user->user_meta_data = NULL;
}

CustomDataStruct *schema_alloc_custom_struct(NvDsUserMeta *user)
{
    if (!user || user->user_meta_data) return NULL;
    CustomDataStruct *payload = g_new0(CustomDataStruct, 1);
    user->user_meta_data = payload;
    user->base_meta.copy_func = schema_custom_copy;
    user->base_meta.release_func = schema_custom_release;
    return payload;
}

void *schema_tracker_batch_item(const NvDsTargetMiscDataBatch *batch, unsigned index)
{
    return batch && batch->list && index < batch->numFilled ? &batch->list[index] : NULL;
}

void *schema_tracker_stream_item(const NvDsTargetMiscDataStream *stream, unsigned index)
{
    return stream && stream->list && index < stream->numFilled ? &stream->list[index] : NULL;
}

void *schema_tracker_object_item(const NvDsTargetMiscDataObject *object, unsigned index)
{
    return object && object->list && index < object->numObj ? &object->list[index] : NULL;
}

void schema_tracker_frame_bbox(const NvDsTargetMiscDataFrame *frame, float *out)
{
    if (!frame || !out) return;
    out[0] = frame->tBbox.left;
    out[1] = frame->tBbox.top;
    out[2] = frame->tBbox.width;
    out[3] = frame->tBbox.height;
}

void *schema_optical_flow_data(const NvDsOpticalFlowMeta *meta)
{
    return meta ? meta->data : NULL;
}

unsigned schema_measure_buffer_latency(void *buffer, unsigned *source_id, unsigned *frame_num,
                                       double *comp_in, double *latency, unsigned cap)
{
    if (!buffer || !source_id || !frame_num || !comp_in || !latency)
        return 0;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta((GstBuffer *)buffer);
    if (!batch || !batch->max_frames_in_batch || batch->max_frames_in_batch > 1024)
        return 0;
    NvDsFrameLatencyInfo *info = g_new0(NvDsFrameLatencyInfo, batch->max_frames_in_batch);
    unsigned count = nvds_measure_buffer_latency((GstBuffer *)buffer, info);
    unsigned n = count < cap ? count : cap;
    for (unsigned i = 0; i < n; i++) {
        source_id[i] = info[i].source_id;
        frame_num[i] = info[i].frame_num;
        comp_in[i] = info[i].comp_in_timestamp;
        latency[i] = info[i].latency;
    }
    g_free(info);
    return n;
}

unsigned schema_tensor_unique_id(const NvDsInferTensorMeta *meta)
{
    return meta ? meta->unique_id : 0;
}

unsigned schema_tensor_num_layers(const NvDsInferTensorMeta *meta)
{
    return meta ? meta->num_output_layers : 0;
}

void *schema_tensor_device_buffers(const NvDsInferTensorMeta *meta)
{
    return meta ? meta->out_buf_ptrs_dev : NULL;
}

const NvDsInferLayerInfo *schema_tensor_layer(const NvDsInferTensorMeta *meta, unsigned index)
{
    return meta && meta->output_layers_info && index < meta->num_output_layers
               ? &meta->output_layers_info[index] : NULL;
}

void *schema_tensor_layer_host_buffer(const NvDsInferTensorMeta *meta, unsigned index)
{
    if (!meta || index >= meta->num_output_layers) return NULL;
    if (meta->out_buf_ptrs_host && meta->out_buf_ptrs_host[index])
        return meta->out_buf_ptrs_host[index];
    return meta->output_layers_info ? meta->output_layers_info[index].buffer : NULL;
}

const char *schema_layer_name(const NvDsInferLayerInfo *layer)
{
    return layer ? layer->layerName : NULL;
}

int schema_layer_data_type(const NvDsInferLayerInfo *layer)
{
    return layer ? (int)layer->dataType : -1;
}

int schema_layer_is_input(const NvDsInferLayerInfo *layer)
{
    return layer ? layer->isInput : 0;
}

guint64 schema_layer_num_elements(const NvDsInferLayerInfo *layer)
{
    return layer ? layer->inferDims.numElements : 0;
}

unsigned schema_layer_num_dims(const NvDsInferLayerInfo *layer)
{
    return layer ? layer->inferDims.numDims : 0;
}

unsigned schema_layer_dim(const NvDsInferLayerInfo *layer, unsigned index)
{
    return layer && index < layer->inferDims.numDims && index < NVDSINFER_MAX_DIMS
               ? layer->inferDims.d[index] : 0;
}

void schema_generate_ts_rfc3339(char *buffer, int size)
{
    if (!buffer || size <= 0) return;
    GDateTime *now = g_date_time_new_now_utc();
    char *stamp = g_date_time_format(now, "%Y-%m-%dT%H:%M:%SZ");
    g_strlcpy(buffer, stamp, (size_t)size);
    g_free(stamp);
    g_date_time_unref(now);
}
