/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract: nvds_msg2p_ctx_create(type) + nvds_msg2p_generate() from a filled
 * NvDsEventMsgMeta (includes/nvdsmeta_schema.h, src/libs/nvmsgconv/nvmsgconv.h).
 *
 * MINIMAL JSON keeps objectId / classId / frameId / bbox.{left,top,width,height}.
 * DEEPSTREAM JSON is the DeepStream full schema (mdsversion 1.0); its keys are
 * checked in depth by test_nvmsgconv_schema.py -- here only that it is that
 * schema and not a flat NvDsEventMsgMeta dump.
 * PROTOBUF is proto3 of src/libs/nvmsgconv/nvds_event_msg.proto; parse back
 * objClassId, bbox, objectId from wire tags (not from the encoder).
 *
 * Context contract (upstream src/utils/nvmsgconv/nvmsgconv.cpp +
 * deepstream_schema.cpp nvds_msg2p_parse_key_value):
 *   - a key-value msgconv config ([sensorN]/[placeN]/[analyticsN]) is parsed
 *     at ctx_create; unreadable file, bad group id or a location / coordinate
 *     list that is not exactly 3 values -> NULL context;
 *   - NVDS_PAYLOAD_CUSTOM payload is the "CUSTOM Schema" string, size incl. NUL.
 *   - mainstream: file == NULL is accepted for every type (the element creates
 *     its context before any config is known); sensor/place/analytics are null.
 */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <glib/gstdio.h>

#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "nvmsgconv.h"

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

/* nvds_event_msg.proto field numbers (frozen schema names). */
#define PB_BBOX 3
#define PB_BBOX_TOP 1
#define PB_BBOX_LEFT 2
#define PB_BBOX_WIDTH 3
#define PB_BBOX_HEIGHT 4
#define PB_OBJ_CLASS_ID 6
#define PB_OBJECT_ID 15

static int json_has(const char *s, const char *needle)
{
    return s && needle && strstr(s, needle) != NULL;
}

static void fill_event(NvDsEventMsgMeta *m)
{
    memset(m, 0, sizeof *m);
    m->type = NVDS_EVENT_MOVING;
    m->objType = NVDS_OBJECT_TYPE_PERSON;
    m->objectId = (gchar *)"trk-7";
    m->objClassId = 7;
    m->frameId = 12;
    m->bbox.left = 10.5f;
    m->bbox.top = 20.f;
    m->bbox.width = 30.f;
    m->bbox.height = 40.f;
    m->sensorId = 3;
    m->moduleId = 4;
    m->placeId = 5;
    m->componentId = 6;
    m->trackingId = 99;
    m->confidence = 0.9;
    m->ts = (gchar *)"2018-04-11T04:59:59.828Z";
    m->sensorStr = (gchar *)"cam-0";
    m->otherAttrs = (gchar *)"color=red";
    m->videoPath = (gchar *)"/tmp/v.mp4";
    m->location.lat = 37.5;
    m->location.lon = -121.5;
    m->location.alt = 10.0;
    m->coordinate.x = 1.0;
    m->coordinate.y = 2.0;
    m->coordinate.z = 3.0;
    m->visibility = 0.8f;
}

static int read_varint(const uint8_t **p, const uint8_t *end, uint64_t *out)
{
    uint64_t v = 0;
    int shift = 0;
    while (*p < end) {
        uint8_t b = *(*p)++;
        v |= (uint64_t)(b & 0x7f) << shift;
        if ((b & 0x80) == 0) {
            *out = v;
            return 1;
        }
        shift += 7;
        if (shift > 63)
            return 0;
    }
    return 0;
}

static int skip_wt(const uint8_t **p, const uint8_t *end, int wt)
{
    uint64_t n;
    switch (wt) {
        case 0:
            return read_varint(p, end, &n);
        case 1:
            if (*p + 8 > end)
                return 0;
            *p += 8;
            return 1;
        case 2:
            if (!read_varint(p, end, &n) || *p + (size_t)n > end)
                return 0;
            *p += (size_t)n;
            return 1;
        case 5:
            if (*p + 4 > end)
                return 0;
            *p += 4;
            return 1;
        default:
            return 0;
    }
}

static int read_f32(const uint8_t **p, const uint8_t *end, float *out)
{
    uint32_t u;
    if (*p + 4 > end)
        return 0;
    u = (uint32_t)(*p)[0] | ((uint32_t)(*p)[1] << 8) | ((uint32_t)(*p)[2] << 16) |
        ((uint32_t)(*p)[3] << 24);
    memcpy(out, &u, 4);
    *p += 4;
    return 1;
}

static int parse_bbox(const uint8_t *b, size_t n, float *top, float *left, float *width,
                      float *height)
{
    const uint8_t *p = b, *end = b + n;
    *top = *left = *width = *height = 0.f;
    while (p < end) {
        uint64_t key;
        uint32_t fn, wt;
        if (!read_varint(&p, end, &key))
            return 0;
        fn = (uint32_t)(key >> 3);
        wt = (uint32_t)(key & 7);
        if (wt == 5 && fn >= PB_BBOX_TOP && fn <= PB_BBOX_HEIGHT) {
            float f;
            if (!read_f32(&p, end, &f))
                return 0;
            if (fn == PB_BBOX_TOP)
                *top = f;
            else if (fn == PB_BBOX_LEFT)
                *left = f;
            else if (fn == PB_BBOX_WIDTH)
                *width = f;
            else
                *height = f;
        }
        else if (!skip_wt(&p, end, (int)wt)) {
            return 0;
        }
    }
    return 1;
}

static int parse_event_pb(const uint8_t *b, size_t n, int32_t *class_id, float *top, float *left,
                          float *width, float *height, char *oid, size_t oid_sz)
{
    const uint8_t *p = b, *end = b + n;
    *class_id = 0;
    *top = *left = *width = *height = 0.f;
    if (oid_sz)
        oid[0] = 0;
    while (p < end) {
        uint64_t key, len, vint;
        uint32_t fn, wt;
        if (!read_varint(&p, end, &key))
            return 0;
        fn = (uint32_t)(key >> 3);
        wt = (uint32_t)(key & 7);
        if (fn == PB_OBJ_CLASS_ID && wt == 0) {
            if (!read_varint(&p, end, &vint))
                return 0;
            *class_id = (int32_t)vint;
        }
        else if (fn == PB_OBJECT_ID && wt == 2) {
            if (!read_varint(&p, end, &len) || p + (size_t)len > end)
                return 0;
            if (oid_sz) {
                size_t cpy = (size_t)len < oid_sz - 1 ? (size_t)len : oid_sz - 1;
                memcpy(oid, p, cpy);
                oid[cpy] = 0;
            }
            p += (size_t)len;
        }
        else if (fn == PB_BBOX && wt == 2) {
            if (!read_varint(&p, end, &len) || p + (size_t)len > end)
                return 0;
            if (!parse_bbox(p, (size_t)len, top, left, width, height))
                return 0;
            p += (size_t)len;
        }
        else if (!skip_wt(&p, end, (int)wt)) {
            return 0;
        }
    }
    return 1;
}

static void test_minimal_compat(void)
{
    NvDsMsg2pCtx *ctx = nvds_msg2p_ctx_create(NULL, NVDS_PAYLOAD_DEEPSTREAM_MINIMAL);
    NvDsEventMsgMeta m;
    NvDsEvent ev;
    NvDsPayload *p;

    CHECK(ctx != NULL, "minimal create");
    memset(&m, 0, sizeof m);
    m.objectId = (gchar *)"trk-7";
    m.objClassId = 0;
    m.frameId = 12;
    m.bbox.left = 10.5f;
    m.bbox.top = 20.f;
    m.bbox.width = 30.f;
    m.bbox.height = 40.f;
    ev.eventType = 0;
    ev.metadata = &m;
    p = nvds_msg2p_generate(ctx, &ev, 1);
    CHECK(p != NULL && p->payload != NULL, "minimal generate");
    CHECK(p->payloadSize == strlen((char *)p->payload), "minimal size");
    CHECK(json_has((char *)p->payload, "trk-7"), "objectId");
    CHECK(json_has((char *)p->payload, "\"left\":10.5"), "bbox left");
    CHECK(json_has((char *)p->payload, "\"frameId\":12"), "frameId");
    CHECK(json_has((char *)p->payload, "\"classId\":"), "classId key");
    nvds_msg2p_release(ctx, p);
    nvds_msg2p_ctx_destroy(ctx);
}

static void test_ctx_types(void)
{
    static const NvDsPayloadType types[] = {
        NVDS_PAYLOAD_DEEPSTREAM, NVDS_PAYLOAD_DEEPSTREAM_MINIMAL, NVDS_PAYLOAD_DEEPSTREAM_PROTOBUF};
    NvDsEventMsgMeta m;
    NvDsEvent ev;
    guint i;

    fill_event(&m);
    ev.eventType = m.type;
    ev.metadata = &m;

    for (i = 0; i < G_N_ELEMENTS(types); i++) {
        NvDsMsg2pCtx *ctx = nvds_msg2p_ctx_create(NULL, types[i]);
        NvDsPayload *p;
        CHECK(ctx != NULL, "ctx create");
        CHECK(ctx && ctx->payloadType == types[i], "payloadType stored");
        p = nvds_msg2p_generate(ctx, &ev, 1);
        CHECK(p != NULL && p->payload != NULL && p->payloadSize > 0, "generate filled meta");
        if (types[i] == NVDS_PAYLOAD_DEEPSTREAM_PROTOBUF) {
            int32_t cls = -1;
            float top = 0, left = 0, width = 0, height = 0;
            char oid[32];
            CHECK(((const char *)p->payload)[0] != '{', "protobuf is not JSON");
            CHECK(parse_event_pb((const uint8_t *)p->payload, p->payloadSize, &cls, &top, &left,
                                 &width, &height, oid, sizeof oid),
                  "protobuf parse");
            CHECK(cls == 7, "protobuf objClassId");
            CHECK(left == 10.5f, "protobuf bbox left");
            CHECK(top == 20.f, "protobuf bbox top");
            CHECK(width == 30.f, "protobuf bbox width");
            CHECK(height == 40.f, "protobuf bbox height");
            CHECK(strcmp(oid, "trk-7") == 0, "protobuf objectId");
        }
        else if (types[i] == NVDS_PAYLOAD_DEEPSTREAM) {
            const char *js = (const char *)p->payload;
            CHECK(js[0] == '{', "JSON object");
            CHECK(json_has(js, "mdsversion"), "DEEPSTREAM is the DS full schema");
            CHECK(json_has(js, "messageid"), "DEEPSTREAM messageid");
            CHECK(json_has(js, "2018-04-11T04:59:59.828Z"), "DEEPSTREAM @timestamp value");
            CHECK(!json_has(js, "\"objClassId\""), "DEEPSTREAM is not a flat meta dump");
            CHECK(!json_has(js, "\"sensorStr\""), "DEEPSTREAM is not a flat meta dump");
        }
        else {
            const char *js = (const char *)p->payload;
            CHECK(js[0] == '{', "JSON object");
            CHECK(json_has(js, "\"objectId\":\"trk-7\""), "JSON objectId");
            CHECK(json_has(js, "\"bbox\""), "JSON bbox");
            CHECK(json_has(js, "\"left\":10.5"), "JSON bbox left");
            CHECK(json_has(js, "\"top\":"), "JSON bbox top");
            CHECK(json_has(js, "\"width\":"), "JSON bbox width");
            CHECK(json_has(js, "\"height\":"), "JSON bbox height");
            CHECK(json_has(js, "\"frameId\":12"), "JSON frameId");
            CHECK(json_has(js, "\"classId\":7"), "MINIMAL classId");
        }
        nvds_msg2p_release(ctx, p);
        nvds_msg2p_ctx_destroy(ctx);
    }
}

static void test_generate_multiple(void)
{
    NvDsMsg2pCtx *ctx = nvds_msg2p_ctx_create(NULL, NVDS_PAYLOAD_DEEPSTREAM);
    NvDsEventMsgMeta m[2];
    NvDsEvent ev[2];
    guint n = 0;
    NvDsPayload **arr;

    fill_event(&m[0]);
    fill_event(&m[1]);
    /* UNKNOWN object type: DS full schema names the object sub-object by objectId. */
    m[0].objType = NVDS_OBJECT_TYPE_UNKNOWN;
    m[1].objType = NVDS_OBJECT_TYPE_UNKNOWN;
    m[1].objectId = (gchar *)"trk-8";
    m[1].objClassId = 8;
    ev[0].eventType = m[0].type;
    ev[0].metadata = &m[0];
    ev[1].eventType = m[1].type;
    ev[1].metadata = &m[1];
    arr = nvds_msg2p_generate_multiple(ctx, ev, 2, &n);
    CHECK(arr != NULL && n == 2, "generate_multiple count");
    if (arr && n == 2) {
        CHECK(arr[0] && json_has((char *)arr[0]->payload, "trk-7"), "multiple[0]");
        CHECK(arr[1] && json_has((char *)arr[1]->payload, "trk-8"), "multiple[1]");
        nvds_msg2p_release(ctx, arr[0]);
        nvds_msg2p_release(ctx, arr[1]);
        g_free(arr);
    }
    nvds_msg2p_ctx_destroy(ctx);
}

static void test_generate_new(void)
{
    NvDsMsg2pCtx *ctx = nvds_msg2p_ctx_create(NULL, NVDS_PAYLOAD_DEEPSTREAM_MINIMAL);
    NvDsObjectMeta obj;
    NvDsFrameMeta frame;
    NvDsMsg2pMetaInfo info;
    NvDsPayload *p;

    memset(&obj, 0, sizeof obj);
    memset(&frame, 0, sizeof frame);
    obj.class_id = 7;
    obj.obj_label[0] = 'c';
    obj.obj_label[1] = 'a';
    obj.obj_label[2] = 'r';
    obj.obj_label[3] = 0;
    obj.rect_params.left = 10.5f;
    obj.rect_params.top = 20.f;
    obj.rect_params.width = 30.f;
    obj.rect_params.height = 40.f;
    frame.frame_num = 12;
    memset(&info, 0, sizeof info);
    info.objMeta = &obj;
    info.frameMeta = &frame;
    info.mediaType = (gchar *)"video";
    p = nvds_msg2p_generate_new(ctx, &info);
    CHECK(p != NULL && p->payload != NULL, "generate_new");
    CHECK(json_has((char *)p->payload, "car"), "generate_new objectId from obj_label");
    CHECK(json_has((char *)p->payload, "\"classId\":7"), "generate_new classId");
    CHECK(json_has((char *)p->payload, "\"frameId\":12"), "generate_new frameId");
    CHECK(json_has((char *)p->payload, "\"left\":10.5"), "generate_new bbox");
    nvds_msg2p_release(ctx, p);
    nvds_msg2p_ctx_destroy(ctx);
}

static char *write_tmp_config(const char *body)
{
    gchar *path = NULL;
    GError *err = NULL;
    gint fd = g_file_open_tmp("nvmsgconv-XXXXXX.txt", &path, &err);
    if (fd < 0) {
        g_clear_error(&err);
        return NULL;
    }
    close(fd);
    if (!g_file_set_contents(path, body, -1, NULL)) {
        g_free(path);
        return NULL;
    }
    return path;
}

static void expect_ctx_null(const char *body, const char *what)
{
    char *path = write_tmp_config(body);
    NvDsMsg2pCtx *ctx;
    CHECK(path != NULL, "tmp config");
    if (!path)
        return;
    ctx = nvds_msg2p_ctx_create(path, NVDS_PAYLOAD_DEEPSTREAM);
    CHECK(ctx == NULL, what);
    if (ctx)
        nvds_msg2p_ctx_destroy(ctx);
    g_unlink(path);
    g_free(path);
}

static void test_config_file(const char *fixture)
{
    NvDsMsg2pCtx *ctx;

    ctx = nvds_msg2p_ctx_create(fixture, NVDS_PAYLOAD_DEEPSTREAM);
    CHECK(ctx != NULL, "DEEPSTREAM ctx with key-value config");
    if (ctx)
        nvds_msg2p_ctx_destroy(ctx);
    ctx = nvds_msg2p_ctx_create(fixture, NVDS_PAYLOAD_DEEPSTREAM_MINIMAL);
    CHECK(ctx != NULL, "MINIMAL ctx with key-value config");
    if (ctx)
        nvds_msg2p_ctx_destroy(ctx);
    ctx = nvds_msg2p_ctx_create(NULL, NVDS_PAYLOAD_DEEPSTREAM);
    CHECK(ctx != NULL, "DEEPSTREAM ctx without config (element default)");
    if (ctx)
        nvds_msg2p_ctx_destroy(ctx);

    ctx = nvds_msg2p_ctx_create("/nonexistent/msgconv_config.txt", NVDS_PAYLOAD_DEEPSTREAM);
    CHECK(ctx == NULL, "unreadable config -> NULL ctx");
    if (ctx)
        nvds_msg2p_ctx_destroy(ctx);

    expect_ctx_null("[sensor0]\nenable=1\nid=A\nlocation=1.0;2.0\n",
                    "sensor location with 2 values -> NULL ctx");
    expect_ctx_null("[place0]\nenable=1\nid=P\ncoordinate=1;2;3;4\n",
                    "place coordinate with 4 values -> NULL ctx");
    expect_ctx_null("[sensorX]\nenable=1\nid=A\n", "sensor group without numeric id -> NULL ctx");
    expect_ctx_null("[analytics]\nenable=1\nid=A\n",
                    "analytics group without numeric id -> NULL ctx");
    expect_ctx_null("not a key file\n", "malformed key file -> NULL ctx");
}

static void test_custom_payload(void)
{
    NvDsMsg2pCtx *ctx = nvds_msg2p_ctx_create(NULL, NVDS_PAYLOAD_CUSTOM);
    NvDsEventMsgMeta m;
    NvDsEvent ev;
    NvDsPayload *p;

    fill_event(&m);
    ev.eventType = m.type;
    ev.metadata = &m;
    CHECK(ctx != NULL, "CUSTOM ctx");
    if (!ctx)
        return;
    p = nvds_msg2p_generate(ctx, &ev, 1);
    CHECK(p && p->payload && strcmp((char *)p->payload, "CUSTOM Schema") == 0,
          "CUSTOM payload string");
    CHECK(p && p->payloadSize == strlen("CUSTOM Schema") + 1, "CUSTOM payload size incl NUL");
    if (p)
        nvds_msg2p_release(ctx, p);
    nvds_msg2p_ctx_destroy(ctx);
}

static void test_edge_contracts_and_yaml_errors(void)
{
    /* NULL-safety and unsupported file/type contracts. */
    nvds_msg2p_ctx_destroy(NULL);
    nvds_msg2p_release(NULL, NULL);
    CHECK(nvds_msg2p_ctx_create("/tmp/unsupported.csv", NVDS_PAYLOAD_DEEPSTREAM) == NULL,
          "CSV config rejected");
    CHECK(nvds_msg2p_ctx_create("/tmp/no-such-msgconv-config.yml", NVDS_PAYLOAD_DEEPSTREAM) == NULL,
          "missing YAML config rejected");
    CHECK(nvds_msg2p_generate(NULL, NULL, 0) == NULL, "generate(NULL) returns NULL");
    CHECK(nvds_msg2p_generate_multiple(NULL, NULL, 0, NULL) == NULL,
          "generate_multiple(NULL count) returns NULL");
    guint cnt = 99;
    CHECK(nvds_msg2p_generate_multiple(NULL, NULL, 0, &cnt) == NULL && cnt == 0,
          "generate_multiple(NULL ctx) sets count=0");
    CHECK(nvds_msg2p_generate_new(NULL, NULL) == NULL, "generate_new(NULL) returns NULL");
    cnt = 99;
    CHECK(nvds_msg2p_generate_multiple_new(NULL, NULL, &cnt) == NULL && cnt == 0,
          "generate_multiple_new(NULL) sets count=0");

    /* Invalid YAML config shapes (top-level list, non-map group, non-scalar value). */
    gchar *tmpdir = g_dir_make_tmp("msgconv-yaml-XXXXXX", NULL);
    if (tmpdir) {
        gchar *f1 = g_build_filename(tmpdir, "list.yml", NULL);
        gchar *f2 = g_build_filename(tmpdir, "nonmap.yml", NULL);
        gchar *f3 = g_build_filename(tmpdir, "nonscalar.yml", NULL);
        g_file_set_contents(f1, "- item1\n- item2\n", -1, NULL);
        g_file_set_contents(f2, "sensor0: scalar_not_map\n", -1, NULL);
        g_file_set_contents(f3, "sensor0:\n  enable: [1, 2]\n", -1, NULL);
        CHECK(nvds_msg2p_ctx_create(f1, NVDS_PAYLOAD_DEEPSTREAM) == NULL,
              "top-level YAML list rejected");
        NvDsMsg2pCtx *c2 = nvds_msg2p_ctx_create(f2, NVDS_PAYLOAD_DEEPSTREAM);
        CHECK(c2 != NULL, "non-map YAML group ignored");
        if (c2)
            nvds_msg2p_ctx_destroy(c2);
        CHECK(nvds_msg2p_ctx_create(f3, NVDS_PAYLOAD_DEEPSTREAM) == NULL,
              "non-scalar YAML value rejected");
        g_unlink(f1);
        g_unlink(f2);
        g_unlink(f3);
        g_rmdir(tmpdir);
        g_free(f1);
        g_free(f2);
        g_free(f3);
        g_free(tmpdir);
    }

    /* Unknown payload type returns NULL from generate & generate_multiple. */
    NvDsMsg2pCtx *bad_ctx = nvds_msg2p_ctx_create(NULL, (NvDsPayloadType)99);
    if (bad_ctx) {
        NvDsEventMsgMeta m;
        NvDsEvent ev;
        fill_event(&m);
        ev.eventType = m.type;
        ev.metadata = &m;
        CHECK(nvds_msg2p_generate(bad_ctx, &ev, 1) == NULL, "unknown payloadType -> NULL");
        CHECK(nvds_msg2p_generate_multiple(bad_ctx, &ev, 1, &cnt) == NULL && cnt == 0,
              "unknown payloadType generate_multiple -> NULL");
        nvds_msg2p_ctx_destroy(bad_ctx);
    }

    /* nvds_msg2p_generate_multiple_new + NULL metadata + non-finite double + ext object types. */
    NvDsMsg2pCtx *ctx = nvds_msg2p_ctx_create(NULL, NVDS_PAYLOAD_DEEPSTREAM);
    if (ctx) {
        NvDsEvent ev = {NVDS_EVENT_MOVING, NULL};
        NvDsPayload *p = nvds_msg2p_generate(ctx, &ev, 1);
        CHECK(p != NULL, "DEEPSTREAM generate with NULL event metadata succeeds");
        if (p)
            nvds_msg2p_release(ctx, p);

        NvDsFrameMeta fm;
        NvDsObjectMeta om;
        NvDsMsg2pMetaInfo mi;
        memset(&fm, 0, sizeof fm);
        memset(&om, 0, sizeof om);
        memset(&mi, 0, sizeof mi);
        fm.frame_num = 5;
        fm.source_id = 1;
        om.class_id = 2;
        om.confidence = 0.85f;
        g_strlcpy(om.obj_label, "person", sizeof om.obj_label);
        mi.frameMeta = &fm;
        mi.objMeta = &om;
        NvDsPayload **arr = nvds_msg2p_generate_multiple_new(ctx, &mi, &cnt);
        CHECK(arr != NULL && cnt == 1 && arr[0] != NULL, "generate_multiple_new returns 1 payload");
        if (arr) {
            nvds_msg2p_release(ctx, arr[0]);
            g_free(arr);
        }

        /* Person, Face, VehicleExt, PersonExt, FaceExt + non-finite double -> null. */
        NvDsEventMsgMeta m;
        fill_event(&m);
        m.confidence = NAN;
        NvDsPersonObject po = {
            .gender = (gchar *)"female",
            .hair = (gchar *)"black",
            .cap = (gchar *)"none",
            .apparel = (gchar *)"jacket",
            .age = 30,
        };
        m.objType = NVDS_OBJECT_TYPE_PERSON;
        m.extMsg = &po;
        m.extMsgSize = sizeof po;
        ev.metadata = &m;
        p = nvds_msg2p_generate(ctx, &ev, 1);
        CHECK(p && json_has((char *)p->payload, "\"person\""), "PERSON ext object serialized");
        if (p)
            nvds_msg2p_release(ctx, p);

        NvDsFaceObject fo = {
            .gender = (gchar *)"male",
            .hair = (gchar *)"brown",
            .cap = (gchar *)"none",
            .glasses = (gchar *)"glasses",
            .facialhair = (gchar *)"short",
            .name = (gchar *)"bob",
            .eyecolor = (gchar *)"brown",
            .age = 25,
        };
        m.objType = NVDS_OBJECT_TYPE_FACE;
        m.extMsg = &fo;
        m.extMsgSize = sizeof fo;
        p = nvds_msg2p_generate(ctx, &ev, 1);
        CHECK(p && json_has((char *)p->payload, "\"face\""), "FACE ext object serialized");
        if (p)
            nvds_msg2p_release(ctx, p);

        NvDsVehicleObjectExt ve;
        memset(&ve, 0, sizeof ve);
        ve.type = (gchar *)"suv";
        ve.make = (gchar *)"acme";
        ve.model = (gchar *)"x1";
        ve.color = (gchar *)"blue";
        ve.license = (gchar *)"ABC123";
        ve.region = (gchar *)"CA";
        m.objType = NVDS_OBJECT_TYPE_VEHICLE_EXT;
        m.extMsg = &ve;
        m.extMsgSize = sizeof ve;
        p = nvds_msg2p_generate(ctx, &ev, 1);
        CHECK(p && json_has((char *)p->payload, "\"vehicle\""), "VEHICLE_EXT serialized");
        if (p)
            nvds_msg2p_release(ctx, p);

        NvDsPersonObjectExt pe;
        memset(&pe, 0, sizeof pe);
        pe.gender = (gchar *)"male";
        pe.hair = (gchar *)"brown";
        pe.cap = (gchar *)"hat";
        pe.apparel = (gchar *)"coat";
        pe.age = 40;
        m.objType = NVDS_OBJECT_TYPE_PERSON_EXT;
        m.extMsg = &pe;
        m.extMsgSize = sizeof pe;
        p = nvds_msg2p_generate(ctx, &ev, 1);
        CHECK(p && json_has((char *)p->payload, "\"person\""), "PERSON_EXT serialized");
        if (p)
            nvds_msg2p_release(ctx, p);

        NvDsFaceObjectExt fe;
        memset(&fe, 0, sizeof fe);
        fe.gender = (gchar *)"female";
        fe.hair = (gchar *)"blonde";
        fe.cap = (gchar *)"none";
        fe.glasses = (gchar *)"none";
        fe.facialhair = (gchar *)"none";
        fe.name = (gchar *)"alice";
        fe.eyecolor = (gchar *)"green";
        fe.age = 28;
        m.objType = NVDS_OBJECT_TYPE_FACE_EXT;
        m.extMsg = &fe;
        m.extMsgSize = sizeof fe;
        p = nvds_msg2p_generate(ctx, &ev, 1);
        CHECK(p && json_has((char *)p->payload, "\"face\""), "FACE_EXT serialized");
        if (p)
            nvds_msg2p_release(ctx, p);

        /* PRODUCT_EXT with extMsg, empty extMsg (extMsgSize > 0, extMsg == NULL) for all kinds,
         * unknown objType, NVDS_EVENT_EMPTY, unknown eventType, 3D pose, unknown pose_type. */
        NvDsProductObjectExt pre;
        memset(&pre, 0, sizeof pre);
        pre.brand = (gchar *)"acme";
        pre.type = (gchar *)"box";
        pre.shape = (gchar *)"cube";
        m.objType = NVDS_OBJECT_TYPE_PRODUCT_EXT;
        m.extMsg = &pre;
        m.extMsgSize = sizeof pre;
        m.type = NVDS_EVENT_EMPTY;
        NvDsJoint j3d = {.confidence = 0.9f, .x = 1.0f, .y = 2.0f, .z = 3.0f};
        m.pose.pose_type = 1;
        m.pose.num_joints = 1;
        m.pose.joints = &j3d;
        p = nvds_msg2p_generate(ctx, &ev, 1);
        CHECK(p && json_has((char *)p->payload, "\"product\"") &&
                  json_has((char *)p->payload, "\"empty\"") &&
                  json_has((char *)p->payload, "\"z\""),
              "PRODUCT_EXT, NVDS_EVENT_EMPTY, and 3D pose serialized");
        if (p)
            nvds_msg2p_release(ctx, p);

        m.pose.pose_type = 9;
        m.type = (NvDsEventType)99;
        m.extMsg = NULL;
        m.extMsgSize = 1;
        NvDsObjectType kinds[] = {
            NVDS_OBJECT_TYPE_VEHICLE, NVDS_OBJECT_TYPE_PERSON, NVDS_OBJECT_TYPE_FACE,
            NVDS_OBJECT_TYPE_PRODUCT, (NvDsObjectType)99,
        };
        for (guint k = 0; k < G_N_ELEMENTS(kinds); k++) {
            m.objType = kinds[k];
            p = nvds_msg2p_generate(ctx, &ev, 1);
            CHECK(p != NULL, "empty extMsg / unknown objType / unknown eventType serialized");
            if (p)
                nvds_msg2p_release(ctx, p);
        }
        m.pose.joints = NULL;
        m.pose.num_joints = 0;

        /* generate_new with missing frameMeta returns NULL (hits payload_take_json(NULL) &
         * msgconv_full_from_dsmeta NULL guard), and filters empty classifier + non-blob user meta.
         */
        mi.frameMeta = NULL;
        mi.objMeta = &om;
        CHECK(nvds_msg2p_generate_new(ctx, &mi) == NULL, "generate_new without frameMeta -> NULL");

        NvDsClassifierMeta empty_cm;
        memset(&empty_cm, 0, sizeof empty_cm);
        empty_cm.classifier_type = (gchar *)"";
        GList cm_node = {.data = &empty_cm, .next = NULL, .prev = NULL};
        om.classifier_meta_list = &cm_node;
        NvDsUserMeta non_blob;
        memset(&non_blob, 0, sizeof non_blob);
        non_blob.base_meta.meta_type = NVDS_USER_META;
        GList um_node = {.data = &non_blob, .next = NULL, .prev = NULL};
        fm.frame_user_meta_list = &um_node;
        mi.frameMeta = &fm;
        mi.objMeta = &om;
        p = nvds_msg2p_generate_new(ctx, &mi);
        CHECK(p != NULL, "generate_new skips empty classifier_type and non-blob user meta");
        if (p)
            nvds_msg2p_release(ctx, p);
        om.classifier_meta_list = NULL;
        fm.frame_user_meta_list = NULL;

        nvds_msg2p_ctx_destroy(ctx);
    }

    /* Key-value config edge cases: unknown group, unknown keys, disabled place/analytics,
     * group_id overflow, duplicate group id, invalid string escape in analytics. */
    {
        gchar *tmpdir = g_dir_make_tmp("nvmsgconv-cfg-edge-XXXXXX", NULL);
        gchar *f_ok = g_build_filename(tmpdir, "ok.txt", NULL);
        gchar *f_ovf = g_build_filename(tmpdir, "ovf.txt", NULL);
        gchar *f_dup = g_build_filename(tmpdir, "dup.txt", NULL);
        gchar *f_badstr = g_build_filename(tmpdir, "badstr.txt", NULL);
        g_file_set_contents(f_ok,
                            "[unknown-group]\nfoo=bar\n"
                            "[sensor0]\nenable=1\nid=s0\nextra-key=1\n"
                            "[place0]\nenable=1\nid=p0\nextra-key=1\n"
                            "[place1]\nenable=0\nid=p1\n"
                            "[analytics0]\nenable=1\nid=a0\nextra-key=1\n"
                            "[analytics1]\nenable=0\nid=a1\n",
                            -1, NULL);
        g_file_set_contents(f_ovf, "[sensor99999999999999999999]\nenable=1\nid=s\n", -1, NULL);
        g_file_set_contents(f_dup, "[sensor0]\nenable=1\nid=s0\n[sensor00]\nenable=1\nid=s00\n", -1,
                            NULL);
        g_file_set_contents(f_badstr, "[analytics0]\nenable=1\nid=bad\\xescape\n", -1, NULL);
        NvDsMsg2pCtx *cok = nvds_msg2p_ctx_create(f_ok, NVDS_PAYLOAD_DEEPSTREAM);
        CHECK(cok != NULL, "unknown group/keys and disabled place/analytics load cleanly");
        if (cok)
            nvds_msg2p_ctx_destroy(cok);
        CHECK(nvds_msg2p_ctx_create(f_ovf, NVDS_PAYLOAD_DEEPSTREAM) == NULL,
              "overflowing group id rejected");
        CHECK(nvds_msg2p_ctx_create(f_dup, NVDS_PAYLOAD_DEEPSTREAM) == NULL,
              "duplicate numeric group id rejected");
        CHECK(nvds_msg2p_ctx_create(f_badstr, NVDS_PAYLOAD_DEEPSTREAM) == NULL,
              "invalid string escape in analytics rejected");
        g_unlink(f_ok);
        g_unlink(f_ovf);
        g_unlink(f_dup);
        g_unlink(f_badstr);
        g_rmdir(tmpdir);
        g_free(f_ok);
        g_free(f_ovf);
        g_free(f_dup);
        g_free(f_badstr);
        g_free(tmpdir);
    }

    /* Protobuf empty string & NULL meta edges + direct msgconv_full_from_event(NULL, NULL). */
    {
        extern gchar *nvds_event_msg_pb_pack(const NvDsEventMsgMeta *meta, guint *payload_size);
        extern gchar *msgconv_full_from_event(const void *cfg, const NvDsEventMsgMeta *meta);
        guint pbsz = 0;
        gchar *pb = nvds_event_msg_pb_pack(NULL, &pbsz);
        CHECK(pb != NULL && pbsz > 0, "pb_pack(NULL) emits minimal proto3 frame");
        g_free(pb);
        NvDsMsg2pCtx *empty_ctx = g_new0(NvDsMsg2pCtx, 1);
        nvds_msg2p_ctx_destroy(empty_ctx);
        CHECK(msgconv_full_from_event(NULL, NULL) == NULL, "msgconv_full_from_event(NULL) -> NULL");
    }
}

int main(int argc, char **argv)
{
    test_minimal_compat();
    test_ctx_types();
    test_generate_multiple();
    test_generate_new();
    test_custom_payload();
    test_edge_contracts_and_yaml_errors();
    if (argc > 1)
        test_config_file(argv[1]);
    else
        CHECK(0, "usage: test_nvmsgconv <msgconv_schema_config.txt>");
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("nvmsgconv: ok\n");
    return 0;
}
