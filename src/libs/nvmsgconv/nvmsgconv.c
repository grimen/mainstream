/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvds_msg2p JSON / protobuf generator (GREEN API nvmsgconv.h).
 * JSON keys are frozen NvDsEventMsgMeta / NvDsRect field names
 * (includes/nvdsmeta_schema.h). MINIMAL keeps classId plus those fields.
 * PROTOBUF is proto3 per nvds_event_msg.proto (nvds_event_msg.pb-c.c).
 */
#include "nvmsgconv.h"
#include "nvds_event_msg.pb-c.h"
#include "nvdsmeta.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef MAINSTREAM_HAVE_JSON_GLIB
#include <json-glib/json-glib.h>
#endif

NvDsMsg2pCtx *nvds_msg2p_ctx_create(const gchar *file, NvDsPayloadType type)
{
    NvDsMsg2pCtx *ctx = g_new0(NvDsMsg2pCtx, 1);
    ctx->payloadType = type;
    ctx->privData = file ? g_strdup(file) : NULL;
    return ctx;
}

void nvds_msg2p_ctx_destroy(NvDsMsg2pCtx *ctx)
{
    if (!ctx)
        return;
    g_free(ctx->privData);
    g_free(ctx);
}

static const NvDsEventMsgMeta *meta_or_zero(const NvDsEventMsgMeta *m, NvDsEventMsgMeta *z)
{
    if (m)
        return m;
    memset(z, 0, sizeof *z);
    return z;
}

#ifdef MAINSTREAM_HAVE_JSON_GLIB
static void json_set_bbox(JsonObject *parent, const NvDsEventMsgMeta *m)
{
    JsonObject *bbox = json_object_new();
    json_object_set_double_member(bbox, "left", m->bbox.left);
    json_object_set_double_member(bbox, "top", m->bbox.top);
    json_object_set_double_member(bbox, "width", m->bbox.width);
    json_object_set_double_member(bbox, "height", m->bbox.height);
    json_object_set_object_member(parent, "bbox", bbox);
}

static gchar *json_from_meta(const NvDsEventMsgMeta *m, int full)
{
    NvDsEventMsgMeta z;
    JsonObject *root = json_object_new();
    JsonNode *node;
    JsonGenerator *gen;
    gchar *s;
    const gchar *oid;

    m = meta_or_zero(m, &z);
    oid = m->objectId ? m->objectId : "";

    if (!full) {
        json_object_set_string_member(root, "objectId", oid);
        json_object_set_int_member(root, "classId", m->objClassId);
        json_object_set_int_member(root, "frameId", m->frameId);
        json_set_bbox(root, m);
        json_object_set_int_member(root, "objClassId", m->objClassId);
        json_object_set_int_member(root, "sensorId", m->sensorId);
        json_object_set_int_member(root, "trackingId", (gint64)m->trackingId);
        json_object_set_double_member(root, "confidence", m->confidence);
    }
    else {
        json_object_set_int_member(root, "type", (gint64)m->type);
        json_object_set_int_member(root, "objType", (gint64)m->objType);
        json_set_bbox(root, m);
        {
            JsonObject *loc = json_object_new();
            json_object_set_double_member(loc, "lat", m->location.lat);
            json_object_set_double_member(loc, "lon", m->location.lon);
            json_object_set_double_member(loc, "alt", m->location.alt);
            json_object_set_object_member(root, "location", loc);
        }
        {
            JsonObject *coord = json_object_new();
            json_object_set_double_member(coord, "x", m->coordinate.x);
            json_object_set_double_member(coord, "y", m->coordinate.y);
            json_object_set_double_member(coord, "z", m->coordinate.z);
            json_object_set_object_member(root, "coordinate", coord);
        }
        json_object_set_int_member(root, "objClassId", m->objClassId);
        json_object_set_int_member(root, "sensorId", m->sensorId);
        json_object_set_int_member(root, "moduleId", m->moduleId);
        json_object_set_int_member(root, "placeId", m->placeId);
        json_object_set_int_member(root, "componentId", m->componentId);
        json_object_set_int_member(root, "frameId", m->frameId);
        json_object_set_double_member(root, "confidence", m->confidence);
        json_object_set_int_member(root, "trackingId", (gint64)m->trackingId);
        json_object_set_string_member(root, "ts", m->ts ? m->ts : "");
        json_object_set_string_member(root, "objectId", oid);
        json_object_set_string_member(root, "sensorStr", m->sensorStr ? m->sensorStr : "");
        json_object_set_string_member(root, "otherAttrs", m->otherAttrs ? m->otherAttrs : "");
        json_object_set_string_member(root, "videoPath", m->videoPath ? m->videoPath : "");
        json_object_set_double_member(root, "visibility", m->visibility);
    }

    node = json_node_new(JSON_NODE_OBJECT);
    json_node_take_object(node, root);
    gen = json_generator_new();
    json_generator_set_pretty(gen, FALSE);
    json_generator_set_root(gen, node);
    s = json_generator_to_data(gen, NULL);
    g_object_unref(gen);
    json_node_free(node);
    return s;
}
#else
static void gs_esc(GString *gs, const gchar *s)
{
    g_string_append_c(gs, '"');
    for (; s && *s; s++) {
        if (*s == '"' || *s == '\\')
            g_string_append_c(gs, '\\');
        g_string_append_c(gs, *s);
    }
    g_string_append_c(gs, '"');
}

static gchar *json_from_meta(const NvDsEventMsgMeta *m, int full)
{
    NvDsEventMsgMeta z;
    GString *gs = g_string_sized_new(256);
    const gchar *oid;

    m = meta_or_zero(m, &z);
    oid = m->objectId ? m->objectId : "";

    g_string_append_c(gs, '{');
    if (!full) {
        g_string_append(gs, "\"objectId\":");
        gs_esc(gs, oid);
        g_string_append_printf(
            gs,
            ",\"classId\":%d,\"frameId\":%d,"
            "\"bbox\":{\"left\":%.1f,\"top\":%.1f,\"width\":%.1f,\"height\":%.1f}",
            m->objClassId, m->frameId, m->bbox.left, m->bbox.top, m->bbox.width, m->bbox.height);
        g_string_append_printf(
            gs,
            ",\"objClassId\":%d,\"sensorId\":%d,\"trackingId\":%" G_GUINT64_FORMAT
            ",\"confidence\":%.1f",
            m->objClassId, m->sensorId, m->trackingId, m->confidence);
    }
    else {
        g_string_append_printf(gs, "\"type\":%d,\"objType\":%d,", (int)m->type, (int)m->objType);
        g_string_append_printf(
            gs, "\"bbox\":{\"left\":%.1f,\"top\":%.1f,\"width\":%.1f,\"height\":%.1f},",
            m->bbox.left, m->bbox.top, m->bbox.width, m->bbox.height);
        g_string_append_printf(gs,
                               "\"location\":{\"lat\":%.1f,\"lon\":%.1f,\"alt\":%.1f},"
                               "\"coordinate\":{\"x\":%.1f,\"y\":%.1f,\"z\":%.1f},",
                               m->location.lat, m->location.lon, m->location.alt, m->coordinate.x,
                               m->coordinate.y, m->coordinate.z);
        g_string_append_printf(gs,
                               "\"objClassId\":%d,\"sensorId\":%d,\"moduleId\":%d,\"placeId\":%d,"
                               "\"componentId\":%d,\"frameId\":%d,\"confidence\":%.1f,"
                               "\"trackingId\":%" G_GUINT64_FORMAT ",",
                               m->objClassId, m->sensorId, m->moduleId, m->placeId, m->componentId,
                               m->frameId, m->confidence, m->trackingId);
        g_string_append(gs, "\"ts\":");
        gs_esc(gs, m->ts ? m->ts : "");
        g_string_append(gs, ",\"objectId\":");
        gs_esc(gs, oid);
        g_string_append(gs, ",\"sensorStr\":");
        gs_esc(gs, m->sensorStr ? m->sensorStr : "");
        g_string_append(gs, ",\"otherAttrs\":");
        gs_esc(gs, m->otherAttrs ? m->otherAttrs : "");
        g_string_append(gs, ",\"videoPath\":");
        gs_esc(gs, m->videoPath ? m->videoPath : "");
        g_string_append_printf(gs, ",\"visibility\":%.1f", m->visibility);
    }
    g_string_append_c(gs, '}');
    return g_string_free(gs, FALSE);
}
#endif

static NvDsPayload *payload_from_meta(NvDsMsg2pCtx *ctx, const NvDsEventMsgMeta *m,
                                      guint componentId)
{
    NvDsPayload *p = g_new0(NvDsPayload, 1);
    NvDsPayloadType type = ctx ? ctx->payloadType : NVDS_PAYLOAD_DEEPSTREAM_MINIMAL;

    if (type == NVDS_PAYLOAD_DEEPSTREAM_PROTOBUF) {
        p->payload = nvds_event_msg_pb_pack(m, &p->payloadSize);
    }
    else {
        int full = (type != NVDS_PAYLOAD_DEEPSTREAM_MINIMAL);
        p->payload = json_from_meta(m, full);
        p->payloadSize = p->payload ? (guint)strlen((char *)p->payload) : 0;
    }
    p->componentId = componentId;
    return p;
}

NvDsPayload *nvds_msg2p_generate(NvDsMsg2pCtx *ctx, NvDsEvent *events, guint size)
{
    if (!ctx || !events || size == 0)
        return NULL;
    return payload_from_meta(ctx, events[0].metadata, 0);
}

NvDsPayload **nvds_msg2p_generate_multiple(NvDsMsg2pCtx *ctx, NvDsEvent *events, guint size,
                                           guint *payloadCount)
{
    if (!payloadCount)
        return NULL;
    *payloadCount = 0;
    if (!ctx || !events || size == 0)
        return NULL;
    NvDsPayload **arr = g_new0(NvDsPayload *, size);
    for (guint i = 0; i < size; i++)
        arr[i] = payload_from_meta(ctx, events[i].metadata, 0);
    *payloadCount = size;
    return arr;
}

void nvds_msg2p_release(NvDsMsg2pCtx *ctx, NvDsPayload *p)
{
    (void)ctx;
    if (!p)
        return;
    g_free(p->payload);
    g_free(p);
}

NvDsPayload *nvds_msg2p_generate_new(NvDsMsg2pCtx *ctx, void *metadataInfo)
{
    NvDsMsg2pMetaInfo *info = (NvDsMsg2pMetaInfo *)metadataInfo;
    NvDsEventMsgMeta m;
    if (!ctx || !info)
        return NULL;
    memset(&m, 0, sizeof m);
    NvDsObjectMeta *obj = (NvDsObjectMeta *)info->objMeta;
    if (obj) {
        m.bbox.left = obj->rect_params.left;
        m.bbox.top = obj->rect_params.top;
        m.bbox.width = obj->rect_params.width;
        m.bbox.height = obj->rect_params.height;
        m.objClassId = obj->class_id;
        m.objectId = obj->obj_label;
        m.trackingId = obj->object_id;
        m.confidence = obj->confidence;
    }
    NvDsFrameMeta *fm = (NvDsFrameMeta *)info->frameMeta;
    if (fm) {
        m.frameId = (gint)fm->frame_num;
        m.sensorId = (gint)fm->source_id;
    }
    return payload_from_meta(ctx, &m, 0);
}

NvDsPayload **nvds_msg2p_generate_multiple_new(NvDsMsg2pCtx *ctx, void *metadataInfo,
                                               guint *payloadCount)
{
    if (payloadCount)
        *payloadCount = 0;
    NvDsPayload *p = nvds_msg2p_generate_new(ctx, metadataInfo);
    if (!p)
        return NULL;
    NvDsPayload **arr = g_new0(NvDsPayload *, 1);
    arr[0] = p;
    if (payloadCount)
        *payloadCount = 1;
    return arr;
}
