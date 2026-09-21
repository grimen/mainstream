/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Checked-in protobuf-c encoding of nvds_event_msg.proto (proto3 wire format).
 * Self-contained so tests do not need protoc or libprotobuf-c.
 */
#include "nvds_event_msg.pb-c.h"

#include <string.h>

enum { PB_WT_VARINT = 0, PB_WT_64 = 1, PB_WT_LEN = 2, PB_WT_32 = 5 };

static void ba_varint(GByteArray *ba, guint64 v)
{
    guint8 buf[10];
    guint n = 0;
    while (v >= 0x80) {
        buf[n++] = (guint8)(v | 0x80);
        v >>= 7;
    }
    buf[n++] = (guint8)v;
    g_byte_array_append(ba, buf, n);
}

static void ba_key(GByteArray *ba, guint32 fn, guint32 wt)
{
    ba_varint(ba, ((guint64)fn << 3) | wt);
}

static void ba_int32(GByteArray *ba, guint32 fn, gint32 v)
{
    ba_key(ba, fn, PB_WT_VARINT);
    ba_varint(ba, (guint64)(gint64)v);
}

static void ba_uint64(GByteArray *ba, guint32 fn, guint64 v)
{
    ba_key(ba, fn, PB_WT_VARINT);
    ba_varint(ba, v);
}

static void ba_f32(GByteArray *ba, guint32 fn, float v)
{
    union {
        float f;
        guint32 u;
    } x;
    guint8 b[4];
    x.f = v;
    ba_key(ba, fn, PB_WT_32);
    b[0] = (guint8)x.u;
    b[1] = (guint8)(x.u >> 8);
    b[2] = (guint8)(x.u >> 16);
    b[3] = (guint8)(x.u >> 24);
    g_byte_array_append(ba, b, 4);
}

static void ba_f64(GByteArray *ba, guint32 fn, double v)
{
    union {
        double d;
        guint64 u;
    } x;
    guint8 b[8];
    guint i;
    x.d = v;
    ba_key(ba, fn, PB_WT_64);
    for (i = 0; i < 8; i++)
        b[i] = (guint8)(x.u >> (8 * i));
    g_byte_array_append(ba, b, 8);
}

static void ba_str(GByteArray *ba, guint32 fn, const gchar *s)
{
    gsize n;
    if (!s || !s[0])
        return;
    n = strlen(s);
    ba_key(ba, fn, PB_WT_LEN);
    ba_varint(ba, n);
    g_byte_array_append(ba, (const guint8 *)s, (guint)n);
}

static void ba_msg(GByteArray *ba, guint32 fn, GByteArray *sub)
{
    ba_key(ba, fn, PB_WT_LEN);
    ba_varint(ba, sub->len);
    if (sub->len)
        g_byte_array_append(ba, sub->data, sub->len);
}

gchar *nvds_event_msg_pb_pack(const NvDsEventMsgMeta *meta, guint *payload_size)
{
    NvDsEventMsgMeta z;
    GByteArray *ba, *bbox, *loc, *coord;
    gchar *out;
    guint len;

    if (!meta) {
        memset(&z, 0, sizeof z);
        meta = &z;
    }

    ba = g_byte_array_sized_new(128);
    ba_int32(ba, 1, (gint32)meta->type);
    ba_int32(ba, 2, (gint32)meta->objType);

    bbox = g_byte_array_sized_new(32);
    ba_f32(bbox, 1, meta->bbox.top);
    ba_f32(bbox, 2, meta->bbox.left);
    ba_f32(bbox, 3, meta->bbox.width);
    ba_f32(bbox, 4, meta->bbox.height);
    ba_msg(ba, 3, bbox);
    g_byte_array_free(bbox, TRUE);

    loc = g_byte_array_sized_new(32);
    ba_f64(loc, 1, meta->location.lat);
    ba_f64(loc, 2, meta->location.lon);
    ba_f64(loc, 3, meta->location.alt);
    ba_msg(ba, 4, loc);
    g_byte_array_free(loc, TRUE);

    coord = g_byte_array_sized_new(32);
    ba_f64(coord, 1, meta->coordinate.x);
    ba_f64(coord, 2, meta->coordinate.y);
    ba_f64(coord, 3, meta->coordinate.z);
    ba_msg(ba, 5, coord);
    g_byte_array_free(coord, TRUE);

    ba_int32(ba, 6, meta->objClassId);
    ba_int32(ba, 7, meta->sensorId);
    ba_int32(ba, 8, meta->moduleId);
    ba_int32(ba, 9, meta->placeId);
    ba_int32(ba, 10, meta->componentId);
    ba_int32(ba, 11, meta->frameId);
    ba_f64(ba, 12, meta->confidence);
    ba_uint64(ba, 13, meta->trackingId);
    ba_str(ba, 14, meta->ts);
    ba_str(ba, 15, meta->objectId);
    ba_str(ba, 16, meta->sensorStr);
    ba_str(ba, 17, meta->otherAttrs);
    ba_str(ba, 18, meta->videoPath);
    ba_f32(ba, 19, meta->visibility);

    len = ba->len;
    out = (gchar *)g_byte_array_free(ba, FALSE);
    if (payload_size)
        *payload_size = len;
    return out;
}
