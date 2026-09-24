/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Payload generator driver for test_nvmsgconv_schema.py.
 *
 * usage: nvmsgconv_schema_dump <msgconv-config.txt>
 *
 * Builds fixed NvDsEventMsgMeta / NvDsFrameMeta+NvDsObjectMeta inputs,
 * runs them through nvds_msg2p_* with NVDS_PAYLOAD_DEEPSTREAM and the given
 * config, and prints each payload after a "=== <scenario>" line. The Python
 * checker holds the DeepStream schema expectations; this file only feeds
 * inputs (values are documented next to each scenario in the checker).
 */
#include <stdio.h>
#include <string.h>

#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"
#include "nvmsgconv.h"

static int g_fail;

static void emit(const char *name, NvDsPayload *p)
{
    printf("=== %s\n", name);
    if (!p || !p->payload) {
        printf("<null>\n");
        g_fail++;
        return;
    }
    fwrite(p->payload, 1, p->payloadSize, stdout);
    printf("\n");
}

static void base_event(NvDsEventMsgMeta *m)
{
    memset(m, 0, sizeof *m);
    m->sensorId = 0;
    m->placeId = 0;
    m->moduleId = 0;
    m->frameId = 42;
    m->trackingId = 12345;
    m->confidence = 0.75;
    m->bbox.left = 10.5f;
    m->bbox.top = 20.25f;
    m->bbox.width = 30.f;
    m->bbox.height = 40.f;
    m->location.lat = 1.5;
    m->location.lon = -2.5;
    m->location.alt = 3.25;
    m->coordinate.x = 4.5;
    m->coordinate.y = 5.5;
    m->coordinate.z = 6.5;
    m->ts = (gchar *)"2026-04-11T04:59:59.828Z";
    m->videoPath = (gchar *)"/data/clip.mp4";
}

static void run_event(NvDsMsg2pCtx *ctx, const char *name, NvDsEventMsgMeta *m)
{
    NvDsEvent ev = {.eventType = m->type, .metadata = m};
    NvDsPayload *p = nvds_msg2p_generate(ctx, &ev, 1);
    emit(name, p);
    if (p)
        nvds_msg2p_release(ctx, p);
}

static void scenario_vehicle_entry(NvDsMsg2pCtx *ctx)
{
    NvDsEventMsgMeta m;
    NvDsVehicleObject v = {.type = (gchar *)"sedan",
                           .make = (gchar *)"Bugatti",
                           .model = (gchar *)"M",
                           .color = (gchar *)"blue",
                           .region = (gchar *)"CA",
                           .license = (gchar *)"XYZ123"};
    gdouble sig[2] = {0.125, 0.5};

    base_event(&m);
    m.type = NVDS_EVENT_ENTRY;
    m.objType = NVDS_OBJECT_TYPE_VEHICLE;
    m.extMsg = &v;
    m.extMsgSize = sizeof v;
    m.objSignature.signature = sig;
    m.objSignature.size = 2;
    run_event(ctx, "vehicle_entry", &m);
}

static void scenario_person_exit(NvDsMsg2pCtx *ctx)
{
    NvDsEventMsgMeta m;
    NvDsPersonObject per = {.gender = (gchar *)"female",
                            .hair = (gchar *)"black",
                            .cap = (gchar *)"none",
                            .apparel = (gchar *)"formal",
                            .age = 33};
    NvDsJoint joints[3] = {{.x = 1.f, .y = 2.f, .z = 0.f, .confidence = 0.5f},
                           {.x = 3.f, .y = 4.f, .z = 0.f, .confidence = 0.f},
                           {.x = 5.5f, .y = 6.5f, .z = 0.f, .confidence = 0.25f}};
    float emb[3] = {0.5f, 0.25f, -1.f};

    base_event(&m);
    m.type = NVDS_EVENT_EXIT;
    m.objType = NVDS_OBJECT_TYPE_PERSON;
    m.extMsg = &per;
    m.extMsgSize = sizeof per;
    m.pose.joints = joints;
    m.pose.num_joints = 3;
    m.pose.pose_type = 0;
    m.embedding.embedding_vector = emb;
    m.embedding.embedding_length = 3;
    /* JSON escaping: quote, backslash, newline, tab. */
    m.videoPath = (gchar *)"/tmp/a \"b\"\\\n\tc.mp4";
    run_event(ctx, "person_exit", &m);
}

static void scenario_face_parked(NvDsMsg2pCtx *ctx)
{
    NvDsEventMsgMeta m;
    base_event(&m);
    m.type = NVDS_EVENT_PARKED;
    m.objType = NVDS_OBJECT_TYPE_FACE; /* no extMsg: default face sub-object */
    run_event(ctx, "face_parked", &m);
}

static void scenario_product_moving(NvDsMsg2pCtx *ctx)
{
    NvDsEventMsgMeta m;
    NvDsProductObject prod = {
        .brand = (gchar *)"acme", .type = (gchar *)"box", .shape = (gchar *)"cube"};
    base_event(&m);
    m.type = NVDS_EVENT_MOVING;
    m.objType = NVDS_OBJECT_TYPE_PRODUCT;
    m.extMsg = &prod;
    m.extMsgSize = sizeof prod;
    run_event(ctx, "product_moving", &m);
}

static void scenario_vehicle_ext_stopped(NvDsMsg2pCtx *ctx)
{
    NvDsEventMsgMeta m;
    NvDsVehicleObjectExt v = {.type = (gchar *)"suv",
                              .make = (gchar *)"Volvo",
                              .model = (gchar *)"XC",
                              .color = (gchar *)"red",
                              .region = (gchar *)"OR",
                              .license = (gchar *)"ABC",
                              .mask = NULL};
    GArray *poly0 = g_array_new(FALSE, FALSE, sizeof(gdouble));
    GArray *poly1 = g_array_new(FALSE, FALSE, sizeof(gdouble));
    gdouble p0[4] = {1.0, 2.0, 3.0, 4.0};
    gdouble p1[2] = {5.0, 6.0};
    gint hull[4] = {1, 2, 3, 4};

    g_array_append_vals(poly0, p0, 4);
    g_array_append_vals(poly1, p1, 2);
    v.mask = g_list_append(v.mask, poly0);
    v.mask = g_list_append(v.mask, poly1);

    base_event(&m);
    m.type = NVDS_EVENT_STOPPED;
    m.objType = NVDS_OBJECT_TYPE_VEHICLE_EXT;
    m.extMsg = &v;
    m.extMsgSize = sizeof v;
    m.has3DTracking = true;
    m.visibility = 0.5f;
    m.singleView3DTracking.ptImgFeet[0] = 1.5f;
    m.singleView3DTracking.ptImgFeet[1] = 2.5f;
    m.singleView3DTracking.ptWorldFeet[0] = 3.5f;
    m.singleView3DTracking.ptWorldFeet[1] = 4.5f;
    m.singleView3DTracking.convexHull.points = hull;
    m.singleView3DTracking.convexHull.numFilled = 2;
    run_event(ctx, "vehicle_ext_stopped", &m);

    g_array_free(poly0, TRUE);
    g_array_free(poly1, TRUE);
    g_list_free(v.mask);
}

static void scenario_unknown_ids(NvDsMsg2pCtx *ctx)
{
    NvDsEventMsgMeta m;
    base_event(&m);
    m.type = NVDS_EVENT_RESET;
    m.objType = NVDS_OBJECT_TYPE_UNKNOWN;
    m.objectId = (gchar *)"forklift";
    m.sensorId = 1; /* [sensor1] enable=0 */
    m.placeId = 9;  /* no [place9] */
    m.moduleId = 9; /* no [analytics9] */
    m.ts = NULL;
    m.videoPath = NULL;
    run_event(ctx, "unknown_ids", &m);
}

static void scenario_newapi(NvDsMsg2pCtx *ctx)
{
    NvDsFrameMeta frame;
    NvDsObjectMeta obj;
    NvDsClassifierMeta cls;
    NvDsLabelInfo label;
    NvDsUserMeta um;
    NvDsCustomMsgInfo blob = {.message = (void *)"hello", .size = 5};
    NvDsMsg2pMetaInfo info;
    NvDsPayload *p;

    memset(&frame, 0, sizeof frame);
    memset(&obj, 0, sizeof obj);
    memset(&cls, 0, sizeof cls);
    memset(&label, 0, sizeof label);
    memset(&um, 0, sizeof um);

    frame.source_id = 0;
    frame.frame_num = 7;
    um.base_meta.meta_type = NVDS_CUSTOM_MSG_BLOB;
    um.user_meta_data = &blob;
    frame.frame_user_meta_list = g_list_append(NULL, &um);

    g_strlcpy(obj.obj_label, "car", sizeof obj.obj_label);
    obj.object_id = 77;
    obj.confidence = 0.75f;
    obj.rect_params.left = 10.5f;
    obj.rect_params.top = 20.25f;
    obj.rect_params.width = 30.f;
    obj.rect_params.height = 40.f;
    g_strlcpy(label.result_label, "red", sizeof label.result_label);
    cls.classifier_type = "color";
    cls.label_info_list = g_list_append(NULL, &label);
    obj.classifier_meta_list = g_list_append(NULL, &cls);

    memset(&info, 0, sizeof info);
    info.frameMeta = &frame;
    info.objMeta = &obj;
    info.mediaType = (gchar *)"video";
    p = nvds_msg2p_generate_new(ctx, &info);
    emit("newapi_car", p);
    if (p)
        nvds_msg2p_release(ctx, p);

    g_list_free(frame.frame_user_meta_list);
    g_list_free(cls.label_info_list);
    g_list_free(obj.classifier_meta_list);
}

int main(int argc, char **argv)
{
    NvDsMsg2pCtx *ctx;

    if (argc < 2) {
        fprintf(stderr, "usage: %s <msgconv-config>\n", argv[0]);
        return 2;
    }
    ctx = nvds_msg2p_ctx_create(argv[1], NVDS_PAYLOAD_DEEPSTREAM);
    if (!ctx) {
        fprintf(stderr, "ctx_create(%s) failed\n", argv[1]);
        return 1;
    }
    scenario_vehicle_entry(ctx);
    scenario_person_exit(ctx);
    scenario_face_parked(ctx);
    scenario_product_moving(ctx);
    scenario_vehicle_ext_stopped(ctx);
    scenario_unknown_ids(ctx);
    scenario_newapi(ctx);
    nvds_msg2p_ctx_destroy(ctx);
    return g_fail ? 1 : 0;
}
