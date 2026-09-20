/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Minimal nvds_msg2p JSON generator (GREEN API nvmsgconv.h).
 * Full DeepStream schema / protobuf is a follow-up.
 */
#include "nvmsgconv.h"
#include "nvdsmeta.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

static NvDsPayload *payload_from_meta(const NvDsEventMsgMeta *m, guint componentId)
{
    NvDsPayload *p = g_new0(NvDsPayload, 1);
    gchar buf[1024];
    const gchar *oid = (m && m->objectId) ? m->objectId : "";
    float l = 0, t = 0, w = 0, h = 0;
    gint frame = 0, cls = 0;
    if (m) {
        l = m->bbox.left;
        t = m->bbox.top;
        w = m->bbox.width;
        h = m->bbox.height;
        frame = m->frameId;
        cls = m->objClassId;
    }
    g_snprintf(buf, sizeof buf,
               "{\"objectId\":\"%s\",\"classId\":%d,\"frameId\":%d,"
               "\"bbox\":{\"left\":%.1f,\"top\":%.1f,\"width\":%.1f,\"height\":%.1f}}",
               oid, cls, frame, l, t, w, h);
    p->payload = g_strdup(buf);
    p->payloadSize = (guint)strlen((char *)p->payload);
    p->componentId = componentId;
    return p;
}

NvDsPayload *nvds_msg2p_generate(NvDsMsg2pCtx *ctx, NvDsEvent *events, guint size)
{
    if (!ctx || !events || size == 0)
        return NULL;
    return payload_from_meta(events[0].metadata, 0);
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
        arr[i] = payload_from_meta(events[i].metadata, 0);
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
    if (!ctx || !info)
        return NULL;
    NvDsObjectMeta *obj = (NvDsObjectMeta *)info->objMeta;
    NvDsEventMsgMeta m;
    memset(&m, 0, sizeof m);
    if (obj) {
        m.bbox.left = obj->rect_params.left;
        m.bbox.top = obj->rect_params.top;
        m.bbox.width = obj->rect_params.width;
        m.bbox.height = obj->rect_params.height;
        m.objClassId = obj->class_id;
        m.objectId = obj->obj_label;
    }
    NvDsFrameMeta *fm = (NvDsFrameMeta *)info->frameMeta;
    if (fm)
        m.frameId = (gint)fm->frame_num;
    return payload_from_meta(&m, 0);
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
