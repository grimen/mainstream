/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvds_msgconv_mega: nv.Frame bytes that schema_pb2.Frame.ParseFromString
 * accepts. Old-API generate() gets one camera frame of NvDsEventMsgMeta.
 */
#include "nvmsgconv.h"

#include <string.h>

static void pb_varint(GByteArray *out, guint64 value)
{
    while (value > 0x7f) {
        guint8 byte = (guint8)((value & 0x7f) | 0x80);
        g_byte_array_append(out, &byte, 1);
        value >>= 7;
    }
    guint8 last = (guint8)value;
    g_byte_array_append(out, &last, 1);
}

static void pb_bytes(GByteArray *out, int field, const void *data, size_t n)
{
    pb_varint(out, ((guint64)field << 3) | 2);
    pb_varint(out, n);
    if (n)
        g_byte_array_append(out, data, n);
}

static void pb_string(GByteArray *out, int field, const char *text)
{
    if (!text)
        text = "";
    pb_bytes(out, field, text, strlen(text));
}

static void pb_packed_doubles(GByteArray *out, int field, const double *values, size_t n)
{
    GByteArray *raw = g_byte_array_sized_new(n * 8);
    for (size_t i = 0; i < n; i++) {
        guint8 le[8];
        memcpy(le, &values[i], 8);
        g_byte_array_append(raw, le, 8);
    }
    pb_bytes(out, field, raw->data, raw->len);
    g_byte_array_unref(raw);
}

static NvDsPayload *payload_from(GByteArray *bytes)
{
    NvDsPayload *payload = g_new0(NvDsPayload, 1);
    payload->payload = g_memdup2(bytes->data, bytes->len);
    payload->payloadSize = bytes->len;
    return payload;
}

static void append_object(GByteArray *frame, const NvDsEventMsgMeta *meta)
{
    GByteArray *object;
    GByteArray *bbox;
    char id[32];
    double coords[3];
    if (!meta || !meta->has3DTracking)
        return;
    object = g_byte_array_new();
    g_snprintf(id, sizeof id, "%" G_GUINT64_FORMAT, (guint64)meta->trackingId);
    pb_string(object, 1, id);
    pb_string(object, 3, meta->objectId && meta->objectId[0] ? meta->objectId : "person");
    bbox = g_byte_array_new();
    coords[0] = meta->singleView3DTracking.ptWorldFeet[0];
    coords[1] = meta->singleView3DTracking.ptWorldFeet[1];
    coords[2] = 0.0;
    pb_packed_doubles(bbox, 1, coords, 3);
    pb_bytes(object, 14, bbox->data, bbox->len);
    g_byte_array_unref(bbox);
    pb_bytes(frame, 5, object->data, object->len);
    g_byte_array_unref(object);
}

static NvDsPayload *frame_payload(NvDsEvent *events, guint size)
{
    GByteArray *frame = g_byte_array_new();
    const NvDsEventMsgMeta *first = NULL;
    char id[32];
    for (guint i = 0; i < size; i++) {
        if (events && events[i].metadata) {
            first = events[i].metadata;
            break;
        }
    }
    if (!first) {
        g_byte_array_unref(frame);
        return NULL;
    }
    g_snprintf(id, sizeof id, "%d", first->frameId);
    pb_string(frame, 2, id);
    pb_string(frame, 4, first->sensorStr && first->sensorStr[0] ? first->sensorStr : "");
    for (guint i = 0; i < size; i++)
        if (events && events[i].metadata)
            append_object(frame, events[i].metadata);
    NvDsPayload *payload = payload_from(frame);
    g_byte_array_unref(frame);
    return payload;
}

NvDsMsg2pCtx *nvds_msg2p_ctx_create(const gchar *file, NvDsPayloadType type)
{
    NvDsMsg2pCtx *ctx = g_new0(NvDsMsg2pCtx, 1);
    (void)file;
    ctx->payloadType = type;
    return ctx;
}

void nvds_msg2p_ctx_destroy(NvDsMsg2pCtx *ctx)
{
    g_free(ctx);
}

NvDsPayload *nvds_msg2p_generate(NvDsMsg2pCtx *ctx, NvDsEvent *events, guint size)
{
    (void)ctx;
    return frame_payload(events, size);
}

NvDsPayload **nvds_msg2p_generate_multiple(NvDsMsg2pCtx *ctx, NvDsEvent *events, guint size,
                                           guint *payloadCount)
{
    NvDsPayload *one = nvds_msg2p_generate(ctx, events, size);
    if (!one) {
        if (payloadCount)
            *payloadCount = 0;
        return NULL;
    }
    NvDsPayload **arr = g_new0(NvDsPayload *, 1);
    arr[0] = one;
    if (payloadCount)
        *payloadCount = 1;
    return arr;
}

NvDsPayload *nvds_msg2p_generate_new(NvDsMsg2pCtx *ctx, void *metadataInfo)
{
    (void)ctx;
    (void)metadataInfo;
    return NULL;
}

NvDsPayload **nvds_msg2p_generate_multiple_new(NvDsMsg2pCtx *ctx, void *metadataInfo,
                                               guint *payloadCount)
{
    (void)ctx;
    (void)metadataInfo;
    if (payloadCount)
        *payloadCount = 0;
    return NULL;
}

void nvds_msg2p_release(NvDsMsg2pCtx *ctx, NvDsPayload *payload)
{
    (void)ctx;
    if (!payload)
        return;
    g_free(payload->payload);
    g_free(payload);
}
