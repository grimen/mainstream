/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvds_msg2p JSON / protobuf generator (GREEN API nvmsgconv.h).
 * DEEPSTREAM is the DeepStream full schema (mdsversion 1.0) built from the
 * msgconv config + metadata (msgconv_schema_full.c). MINIMAL JSON keys are
 * frozen NvDsEventMsgMeta / NvDsRect field names (includes/nvdsmeta_schema.h)
 * plus classId. PROTOBUF is proto3 per nvds_event_msg.proto
 * (nvds_event_msg.pb-c.c). CUSTOM is the "CUSTOM Schema" string.
 */
#include "nvmsgconv.h"
#include "msgconv_priv.h"
#include "nvds_event_msg.pb-c.h"
#include "nvdsmeta.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef MAINSTREAM_HAVE_JSON_GLIB
#include <json-glib/json-glib.h>
#endif

/*
 * The msgconv config (static sensor / place / analytics properties) is parsed
 * here for every payload type, as upstream does for key-value and YAML
 * (.yml/.yaml) files. A NULL
 * file is accepted for every type (upstream requires one for DEEPSTREAM): the
 * element creates its context before a config is known, and the full schema
 * then carries null sensor / place / analyticsModule.
 */
NvDsMsg2pCtx *nvds_msg2p_ctx_create(const gchar *file, NvDsPayloadType type)
{
    NvDsMsg2pCtx *ctx;
    MsgconvCfg *cfg = msgconv_cfg_new();

    if (file) {
        gboolean ok;

        if (g_str_has_suffix(file, ".csv")) {
            g_message("nvmsgconv: %s: CSV msgconv configs are not supported", file);
            msgconv_cfg_free(cfg);
            return NULL;
        }
        if (g_str_has_suffix(file, ".yml") || g_str_has_suffix(file, ".yaml"))
            ok = msgconv_cfg_load_yaml(cfg, file);
        else
            ok = msgconv_cfg_load_key_value(cfg, file);
        if (!ok) {
            msgconv_cfg_free(cfg);
            return NULL;
        }
    }
    ctx = g_new0(NvDsMsg2pCtx, 1);
    ctx->payloadType = type;
    ctx->privData = cfg;
    return ctx;
}

void nvds_msg2p_ctx_destroy(NvDsMsg2pCtx *ctx)
{
    if (!ctx)
        return;
    msgconv_cfg_free((MsgconvCfg *)ctx->privData);
    g_free(ctx);
}

static NvDsPayload *payload_take_json(gchar *json)
{
    NvDsPayload *p;
    if (!json)
        return NULL;
    p = g_new0(NvDsPayload, 1);
    p->payload = json;
    p->payloadSize = (guint)strlen(json);
    return p;
}

static NvDsPayload *payload_custom(void)
{
    NvDsPayload *p = g_new0(NvDsPayload, 1);
    p->payload = g_strdup("CUSTOM Schema");
    p->payloadSize = (guint)strlen((char *)p->payload) + 1;
    return p;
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

static gchar *json_from_meta(const NvDsEventMsgMeta *m)
{
    NvDsEventMsgMeta z;
    JsonObject *root = json_object_new();
    JsonNode *node;
    JsonGenerator *gen;
    gchar *s;
    const gchar *oid;

    m = meta_or_zero(m, &z);
    oid = m->objectId ? m->objectId : "";

    json_object_set_string_member(root, "objectId", oid);
    json_object_set_int_member(root, "classId", m->objClassId);
    json_object_set_int_member(root, "frameId", m->frameId);
    json_set_bbox(root, m);
    json_object_set_int_member(root, "objClassId", m->objClassId);
    json_object_set_int_member(root, "sensorId", m->sensorId);
    json_object_set_int_member(root, "trackingId", (gint64)m->trackingId);
    json_object_set_double_member(root, "confidence", m->confidence);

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
    msgconv_json_escape(gs, s);
    g_string_append_c(gs, '"');
}

static gchar *json_from_meta(const NvDsEventMsgMeta *m)
{
    NvDsEventMsgMeta z;
    GString *gs = g_string_sized_new(256);
    const gchar *oid;

    m = meta_or_zero(m, &z);
    oid = m->objectId ? m->objectId : "";

    g_string_append_c(gs, '{');
    g_string_append(gs, "\"objectId\":");
    gs_esc(gs, oid);
    g_string_append_printf(gs,
                           ",\"classId\":%d,\"frameId\":%d,"
                           "\"bbox\":{\"left\":%.1f,\"top\":%.1f,\"width\":%.1f,\"height\":%.1f}",
                           m->objClassId, m->frameId, m->bbox.left, m->bbox.top, m->bbox.width,
                           m->bbox.height);
    g_string_append_printf(gs,
                           ",\"objClassId\":%d,\"sensorId\":%d,\"trackingId\":%" G_GUINT64_FORMAT
                           ",\"confidence\":%.1f",
                           m->objClassId, m->sensorId, m->trackingId, m->confidence);
    g_string_append_c(gs, '}');
    return g_string_free(gs, FALSE);
}
#endif

static NvDsPayload *payload_from_meta(NvDsMsg2pCtx *ctx, const NvDsEventMsgMeta *m,
                                      guint componentId)
{
    NvDsPayload *p;

    switch (ctx->payloadType) {
        case NVDS_PAYLOAD_DEEPSTREAM: {
            NvDsEventMsgMeta z;
            p = payload_take_json(
                msgconv_full_from_event((const MsgconvCfg *)ctx->privData, meta_or_zero(m, &z)));
            break;
        }
        case NVDS_PAYLOAD_DEEPSTREAM_MINIMAL:
            p = payload_take_json(json_from_meta(m));
            break;
        case NVDS_PAYLOAD_DEEPSTREAM_PROTOBUF:
            p = g_new0(NvDsPayload, 1);
            p->payload = nvds_event_msg_pb_pack(m, &p->payloadSize);
            break;
        case NVDS_PAYLOAD_CUSTOM:
            p = payload_custom();
            break;
        default:
            return NULL;
    }
    if (p)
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
    guint n = 0;
    for (guint i = 0; i < size; i++) {
        NvDsPayload *p = payload_from_meta(ctx, events[i].metadata, 0);
        if (p)
            arr[n++] = p;
    }
    if (n == 0) {
        g_free(arr);
        return NULL;
    }
    *payloadCount = n;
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
    if (ctx->payloadType == NVDS_PAYLOAD_DEEPSTREAM)
        return payload_take_json(msgconv_full_from_dsmeta((const MsgconvCfg *)ctx->privData,
                                                          (const NvDsFrameMeta *)info->frameMeta,
                                                          (const NvDsObjectMeta *)info->objMeta));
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
