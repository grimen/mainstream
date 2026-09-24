/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * DeepStream full message schema (NVDS_PAYLOAD_DEEPSTREAM, "mdsversion":"1.0").
 *
 * Contract (Apache-2.0 upstream in tree, src/utils/nvmsgconv/deepstream_schema/):
 *   eventmsg_payload.cpp generate_event_message   -> msgconv_full_from_event
 *   dsmeta_payload.cpp   generate_dsmeta_message  -> msgconv_full_from_dsmeta
 * Root: messageid, mdsversion, @timestamp, place, sensor, analyticsModule,
 * object, event, videoPath (+ customMessage for msg2p-newapi). place / sensor /
 * analyticsModule come from the msgconv config and are null when there is no
 * enabled entry for the id.
 *
 * Deliberate differences from the upstream sources (documented, tested):
 *   - SV3DT footLocation3D carries ptWorldFeet (upstream appends it to
 *     footLocation2D and leaves footLocation3D empty);
 *   - pose joints outside the pose2D / pose25D / pose3D name tables are
 *     skipped instead of indexing past the table;
 *   - msg2p-newapi bbox is rect_params as-is (upstream's scale expression
 *     evaluates to 1 for any non-zero source/pipeline size).
 */
#include "msgconv_priv.h"

#include <string.h>

/* pose2D (type 0) and pose25D / pose3D (types 1, 2) joint names. */
static const gchar *const k_pose2d[] = {
    "nose",       "neck",      "right-shoulder", "right-elbow", "right-hand", "left-shoulder",
    "left-elbow", "left-hand", "right-hip",      "right-knee",  "right-foot", "left-hip",
    "left-knee",  "left-foot", "right-eye",      "left-eye",    "right-ear",  "left-ear",
};

static const gchar *const k_pose3d[] = {
    "pelvis",
    "left-hip",
    "right-hip",
    "torso",
    "left-knee",
    "right-knee",
    "neck",
    "left-ankle",
    "right-ankle",
    "left-big-toe",
    "right-big-toe",
    "left-small-toe",
    "right-small-toe",
    "left-heel",
    "right-heel",
    "nose",
    "left-eye",
    "right-eye",
    "left-ear",
    "right-ear",
    "left-shoulder",
    "right-shoulder",
    "left-elbow",
    "right-elbow",
    "left-wrist",
    "right-wrist",
    "left-pinky-knuckle",
    "right-pinky-knuckle",
    "left-middle-tip",
    "right-middle-tip",
    "left-index-knuckle",
    "right-index-knuckle",
    "left-thumb-tip",
    "right-thumb-tip",
};

static const gchar *joint_name(int poseType, int idx)
{
    if (idx < 0)
        return NULL;
    if (poseType == 0)
        return idx < (int)G_N_ELEMENTS(k_pose2d) ? k_pose2d[idx] : NULL;
    if (poseType == 1 || poseType == 2)
        return idx < (int)G_N_ELEMENTS(k_pose3d) ? k_pose3d[idx] : NULL;
    return NULL;
}

static void put_triple(MsgconvJson *w, const gchar *key, const gchar *const names[3],
                       const gdouble v[3])
{
    mj_kv_begin_object(w, key);
    for (int i = 0; i < 3; i++)
        mj_kv_double(w, names[i], v[i]);
    mj_end_object(w);
}

static const gchar *const k_lla[3] = {"lat", "lon", "alt"};
static const gchar *const k_xyz[3] = {"x", "y", "z"};

static void put_uuid(MsgconvJson *w, const gchar *key)
{
    gchar *id = g_uuid_string_random();
    mj_kv_string(w, key, id);
    g_free(id);
}

static void put_sensor(MsgconvJson *w, const MsgconvSensor *s)
{
    mj_key(w, "sensor");
    if (!s) {
        mj_null(w);
        return;
    }
    mj_begin_object(w);
    mj_kv_string(w, "id", s->id);
    mj_kv_string(w, "type", s->type);
    mj_kv_string(w, "description", s->desc);
    put_triple(w, "location", k_lla, s->location);
    put_triple(w, "coordinate", k_xyz, s->coordinate);
    mj_end_object(w);
}

static void put_analytics(MsgconvJson *w, const MsgconvAnalytics *a)
{
    mj_key(w, "analyticsModule");
    if (!a) {
        mj_null(w);
        return;
    }
    mj_begin_object(w);
    mj_kv_string(w, "id", a->id);
    mj_kv_string(w, "description", a->desc);
    mj_kv_string(w, "source", a->source);
    mj_kv_string(w, "version", a->version);
    mj_end_object(w);
}

/* Place sub-object: member name + the key names for place-sub-field1..3. */
typedef struct {
    const gchar *member;
    const gchar *keys[3];
} PlaceSub;

static const PlaceSub k_aisle = {"aisle", {"id", "name", "level"}};
static const PlaceSub k_parking = {"parkingSpot", {"id", "type", "level"}};
static const PlaceSub k_entrance = {"entrance", {"name", "lane", "level"}};
static const PlaceSub k_generic = {"place-sub-field", {"id", "name", "level"}};

static void put_place(MsgconvJson *w, const MsgconvPlace *p, const PlaceSub *sub)
{
    mj_key(w, "place");
    if (!p) {
        mj_null(w);
        return;
    }
    mj_begin_object(w);
    mj_kv_string(w, "id", p->id);
    mj_kv_string(w, "name", p->name);
    mj_kv_string(w, "type", p->type);
    put_triple(w, "location", k_lla, p->location);
    if (sub) {
        mj_kv_begin_object(w, sub->member);
        for (int i = 0; i < 3; i++)
            mj_kv_string(w, sub->keys[i], p->subField[i]);
        put_triple(w, "coordinate", k_xyz, p->coordinate);
        mj_end_object(w);
    }
    mj_end_object(w);
}

static const PlaceSub *place_sub_for_event(const NvDsEventMsgMeta *m)
{
    switch (m->type) {
        case NVDS_EVENT_MOVING:
        case NVDS_EVENT_STOPPED:
            return &k_aisle;
        case NVDS_EVENT_EMPTY:
        case NVDS_EVENT_PARKED:
            return &k_parking;
        case NVDS_EVENT_ENTRY:
        case NVDS_EVENT_EXIT:
            return m->objType == NVDS_OBJECT_TYPE_VEHICLE ? &k_aisle : &k_entrance;
        default:
            return NULL;
    }
}

static const gchar *event_type_str(NvDsEventType t)
{
    switch (t) {
        case NVDS_EVENT_ENTRY:
            return "entry";
        case NVDS_EVENT_EXIT:
            return "exit";
        case NVDS_EVENT_MOVING:
            return "moving";
        case NVDS_EVENT_STOPPED:
            return "stopped";
        case NVDS_EVENT_PARKED:
            return "parked";
        case NVDS_EVENT_EMPTY:
            return "empty";
        case NVDS_EVENT_RESET:
            return "reset";
        default:
            return NULL;
    }
}

static void put_bbox(MsgconvJson *w, gfloat left, gfloat top, gfloat width, gfloat height)
{
    mj_kv_begin_object(w, "bbox");
    mj_kv_int(w, "topleftx", (gint64)left);
    mj_kv_int(w, "toplefty", (gint64)top);
    mj_kv_int(w, "bottomrightx", (gint64)(left + width));
    mj_kv_int(w, "bottomrighty", (gint64)(top + height));
    mj_end_object(w);
}

static void put_vehicle(MsgconvJson *w, const NvDsEventMsgMeta *m, const gchar *const f[6],
                        gboolean have)
{
    static const gchar *const keys[6] = {"type",  "make",         "model",
                                         "color", "licenseState", "license"};
    mj_kv_begin_object(w, "vehicle");
    for (int i = 0; i < 6; i++)
        mj_kv_string(w, keys[i], have ? f[i] : "");
    mj_kv_double(w, "confidence", have ? m->confidence : 1.0);
    mj_end_object(w);
}

/* person: age gender hair cap apparel; face adds glasses facialhair name eyecolor. */
static void put_person_face(MsgconvJson *w, const gchar *member, const NvDsEventMsgMeta *m,
                            guint age, const gchar *const *f, const gchar *const *keys, guint nkeys,
                            gboolean have)
{
    mj_kv_begin_object(w, member);
    mj_kv_int(w, "age", have ? age : 0);
    for (guint i = 0; i < nkeys; i++)
        mj_kv_string(w, keys[i], have ? f[i] : "");
    mj_kv_double(w, "confidence", have ? m->confidence : 1.0);
    mj_end_object(w);
}

static const gchar *const k_person_keys[] = {"gender", "hair", "cap", "apparel"};
static const gchar *const k_face_keys[] = {"gender",     "hair", "cap",     "glasses",
                                           "facialhair", "name", "eyecolor"};

static void put_product(MsgconvJson *w, const gchar *brand, const gchar *type, const gchar *shape)
{
    mj_kv_begin_object(w, "product");
    mj_kv_string(w, "brand", brand);
    mj_kv_string(w, "type", type);
    mj_kv_string(w, "shape", shape);
    mj_end_object(w);
}

/* Type-specific object sub-object; returns the object mask (GList of GArray<gdouble>). */
static GList *put_object_kind(MsgconvJson *w, const NvDsEventMsgMeta *m)
{
    /* extMsgSize set but extMsg NULL: upstream attaches an empty sub-object. */
    gboolean have = m->extMsgSize && m->extMsg;
    gboolean empty = m->extMsgSize && !m->extMsg;

    switch (m->objType) {
        case NVDS_OBJECT_TYPE_VEHICLE:
        case NVDS_OBJECT_TYPE_VEHICLE_EXT: {
            /* NvDsVehicleObjectExt begins with the NvDsVehicleObject members. */
            const NvDsVehicleObject *v = have ? (const NvDsVehicleObject *)m->extMsg : NULL;
            const gchar *f[6] = {v ? v->type : NULL,  v ? v->make : NULL,   v ? v->model : NULL,
                                 v ? v->color : NULL, v ? v->region : NULL, v ? v->license : NULL};
            if (empty) {
                mj_kv_begin_object(w, "vehicle");
                mj_end_object(w);
            }
            else
                put_vehicle(w, m, f, have);
            if (have && m->objType == NVDS_OBJECT_TYPE_VEHICLE_EXT)
                return ((const NvDsVehicleObjectExt *)m->extMsg)->mask;
            return NULL;
        }
        case NVDS_OBJECT_TYPE_PERSON:
        case NVDS_OBJECT_TYPE_PERSON_EXT: {
            const gchar *f[4] = {NULL, NULL, NULL, NULL};
            guint age = 0;
            GList *mask = NULL;
            if (have && m->objType == NVDS_OBJECT_TYPE_PERSON) {
                const NvDsPersonObject *p = m->extMsg;
                f[0] = p->gender, f[1] = p->hair, f[2] = p->cap, f[3] = p->apparel;
                age = p->age;
            }
            else if (have) {
                const NvDsPersonObjectExt *p = m->extMsg;
                f[0] = p->gender, f[1] = p->hair, f[2] = p->cap, f[3] = p->apparel;
                age = p->age;
                mask = p->mask;
            }
            if (empty) {
                mj_kv_begin_object(w, "person");
                mj_end_object(w);
            }
            else
                put_person_face(w, "person", m, age, f, k_person_keys, G_N_ELEMENTS(k_person_keys),
                                have);
            return mask;
        }
        case NVDS_OBJECT_TYPE_FACE:
        case NVDS_OBJECT_TYPE_FACE_EXT: {
            const gchar *f[7] = {NULL};
            guint age = 0;
            GList *mask = NULL;
            if (have && m->objType == NVDS_OBJECT_TYPE_FACE) {
                const NvDsFaceObject *p = m->extMsg;
                f[0] = p->gender, f[1] = p->hair, f[2] = p->cap, f[3] = p->glasses;
                f[4] = p->facialhair, f[5] = p->name, f[6] = p->eyecolor;
                age = p->age;
            }
            else if (have) {
                const NvDsFaceObjectExt *p = m->extMsg;
                f[0] = p->gender, f[1] = p->hair, f[2] = p->cap, f[3] = p->glasses;
                f[4] = p->facialhair, f[5] = p->name, f[6] = p->eyecolor;
                age = p->age;
                mask = p->mask;
            }
            if (empty) {
                mj_kv_begin_object(w, "face");
                mj_end_object(w);
            }
            else
                put_person_face(w, "face", m, age, f, k_face_keys, G_N_ELEMENTS(k_face_keys), have);
            return mask;
        }
        case NVDS_OBJECT_TYPE_PRODUCT:
        case NVDS_OBJECT_TYPE_PRODUCT_EXT: {
            /* NvDsProductObjectExt begins with the NvDsProductObject members. */
            const NvDsProductObject *p = have ? (const NvDsProductObject *)m->extMsg : NULL;
            if (empty) {
                mj_kv_begin_object(w, "product");
                mj_end_object(w);
            }
            else
                put_product(w, p ? p->brand : "", p ? p->type : "", p ? p->shape : "");
            if (have && m->objType == NVDS_OBJECT_TYPE_PRODUCT_EXT)
                return ((const NvDsProductObjectExt *)m->extMsg)->mask;
            return NULL;
        }
        case NVDS_OBJECT_TYPE_UNKNOWN:
            /* no attributes; empty sub-object named by objectId */
            if (m->objectId) {
                mj_kv_begin_object(w, m->objectId);
                mj_end_object(w);
            }
            return NULL;
        default:
            return NULL;
    }
}

static void put_pose(MsgconvJson *w, const NvDsJoints *pose)
{
    mj_kv_begin_object(w, "pose");
    for (int i = 0; pose->joints && i < pose->num_joints; i++) {
        const NvDsJoint *j = &pose->joints[i];
        const gchar *name = joint_name(pose->pose_type, i);
        if (!(j->confidence > 0.0f) || !name)
            continue;
        mj_kv_begin_object(w, name);
        mj_kv_int(w, "x", (gint64)j->x);
        mj_kv_int(w, "y", (gint64)j->y);
        if (pose->pose_type != 0)
            mj_kv_int(w, "z", (gint64)j->z);
        mj_kv_double(w, "confidence", j->confidence);
        mj_end_object(w);
    }
    mj_end_object(w);
}

static void put_object_from_event(MsgconvJson *w, const NvDsEventMsgMeta *m)
{
    gchar tid[32];
    GList *mask;

    g_snprintf(tid, sizeof tid, "%" G_GUINT64_FORMAT, m->trackingId);
    mj_kv_begin_object(w, "object");
    mj_kv_string(w, "id", tid);
    mj_kv_double(w, "speed", 0.0);
    mj_kv_double(w, "direction", 0.0);
    mj_kv_double(w, "orientation", 0.0);
    mask = put_object_kind(w, m);
    put_bbox(w, m->bbox.left, m->bbox.top, m->bbox.width, m->bbox.height);

    if (mask) {
        mj_kv_begin_array(w, "maskoutline");
        for (GList *l = mask; l; l = l->next) {
            const GArray *poly = l->data;
            mj_begin_array(w);
            for (guint i = 0; poly && i < poly->len; i++)
                mj_double(w, g_array_index(poly, gdouble, i));
            mj_end_array(w);
        }
        mj_end_array(w);
    }
    if (m->objSignature.size && m->objSignature.signature) {
        mj_kv_begin_array(w, "signature");
        for (guint i = 0; i < m->objSignature.size; i++)
            mj_double(w, m->objSignature.signature[i]);
        mj_end_array(w);
    }
    {
        const gdouble loc[3] = {m->location.lat, m->location.lon, m->location.alt};
        const gdouble xyz[3] = {m->coordinate.x, m->coordinate.y, m->coordinate.z};
        put_triple(w, "location", k_lla, loc);
        put_triple(w, "coordinate", k_xyz, xyz);
    }
    put_pose(w, &m->pose);

    if (m->embedding.embedding_vector && m->embedding.embedding_length) {
        mj_kv_begin_object(w, "embedding");
        mj_kv_int(w, "embedding_length", m->embedding.embedding_length);
        mj_kv_begin_array(w, "embedding_vector");
        for (guint i = 0; i < m->embedding.embedding_length; i++)
            mj_double(w, m->embedding.embedding_vector[i]);
        mj_end_array(w);
        mj_end_object(w);
    }

    if (m->has3DTracking) {
        const NvDs3DTracking *t = &m->singleView3DTracking;
        mj_kv_begin_object(w, "SV3DT");
        mj_kv_double(w, "visibility", m->visibility);
        mj_kv_begin_array(w, "footLocation2D");
        mj_double(w, t->ptImgFeet[0]);
        mj_double(w, t->ptImgFeet[1]);
        mj_end_array(w);
        mj_kv_begin_array(w, "footLocation3D");
        mj_double(w, t->ptWorldFeet[0]);
        mj_double(w, t->ptWorldFeet[1]);
        mj_end_array(w);
        mj_kv_begin_array(w, "convexHull");
        for (guint i = 0; t->convexHull.points && i < t->convexHull.numFilled * 2; i++)
            mj_double(w, t->convexHull.points[i]);
        mj_end_array(w);
        mj_end_object(w);
    }
    mj_end_object(w);
}

gchar *msgconv_full_from_event(const MsgconvCfg *cfg, const NvDsEventMsgMeta *m)
{
    MsgconvJson *w;
    const gchar *etype;

    if (!m)
        return NULL;
    w = mj_new();
    mj_begin_object(w);
    put_uuid(w, "messageid");
    mj_kv_string(w, "mdsversion", "1.0");
    mj_kv_string(w, "@timestamp", m->ts);
    put_place(w, msgconv_cfg_place(cfg, m->placeId), place_sub_for_event(m));
    put_sensor(w, msgconv_cfg_sensor(cfg, m->sensorId));
    put_analytics(w, msgconv_cfg_analytics(cfg, m->moduleId));
    put_object_from_event(w, m);

    mj_kv_begin_object(w, "event");
    put_uuid(w, "id");
    etype = event_type_str(m->type);
    if (etype)
        mj_kv_string(w, "type", etype);
    mj_end_object(w);

    mj_kv_string(w, "videoPath", m->videoPath ? m->videoPath : "");
    mj_end_object(w);
    return mj_finish(w);
}

/* RFC 3339 UTC with milliseconds, e.g. 2026-04-11T04:59:59.828Z */
static gchar *now_rfc3339_ms(void)
{
    GDateTime *now = g_date_time_new_now_utc();
    gchar *base = g_date_time_format(now, "%Y-%m-%dT%H:%M:%S");
    gchar *s = g_strdup_printf("%s.%03dZ", base, g_date_time_get_microsecond(now) / 1000);
    g_free(base);
    g_date_time_unref(now);
    return s;
}

gchar *msgconv_full_from_dsmeta(const MsgconvCfg *cfg, const NvDsFrameMeta *frame,
                                const NvDsObjectMeta *obj)
{
    MsgconvJson *w;
    gchar *ts;
    gchar tid[32];
    gint src;
    guint nblobs = 0;

    if (!frame || !obj)
        return NULL;
    src = (gint)frame->source_id;
    w = mj_new();
    mj_begin_object(w);
    put_uuid(w, "messageid");
    mj_kv_string(w, "mdsversion", "1.0");
    ts = now_rfc3339_ms();
    mj_kv_string(w, "@timestamp", ts);
    g_free(ts);
    put_place(w, msgconv_cfg_place(cfg, src), &k_generic);
    put_sensor(w, msgconv_cfg_sensor(cfg, src));
    put_analytics(w, msgconv_cfg_analytics(cfg, src));

    g_snprintf(tid, sizeof tid, "%" G_GUINT64_FORMAT, obj->object_id);
    mj_kv_begin_object(w, "object");
    mj_kv_string(w, "id", tid);
    mj_kv_double(w, "speed", 0.0);
    mj_kv_double(w, "direction", 0.0);
    mj_kv_double(w, "orientation", 0.0);
    /* object.<obj_label>: detector confidence + one member per classifier type */
    mj_kv_begin_object(w, obj->obj_label);
    mj_kv_double(w, "confidence", obj->confidence);
    for (GList *cl = obj->classifier_meta_list; cl; cl = cl->next) {
        const NvDsClassifierMeta *c = cl->data;
        const NvDsLabelInfo *last = NULL;
        if (!c || !c->classifier_type || !c->classifier_type[0])
            continue;
        for (GList *ll = c->label_info_list; ll; ll = ll->next)
            if (ll->data)
                last = ll->data;
        if (last)
            mj_kv_string(w, c->classifier_type, last->result_label);
    }
    mj_end_object(w);
    put_bbox(w, obj->rect_params.left, obj->rect_params.top, obj->rect_params.width,
             obj->rect_params.height);
    mj_kv_begin_object(w, "location");
    mj_end_object(w);
    mj_kv_begin_object(w, "coordinate");
    mj_end_object(w);
    mj_end_object(w);

    mj_kv_begin_object(w, "event");
    put_uuid(w, "id");
    mj_kv_string(w, "type", "");
    mj_end_object(w);
    mj_kv_string(w, "videoPath", "");

    for (GList *l = frame->frame_user_meta_list; l; l = l->next) {
        const NvDsUserMeta *um = l->data;
        const NvDsCustomMsgInfo *blob;
        gchar *msg;
        if (!um || um->base_meta.meta_type != NVDS_CUSTOM_MSG_BLOB || !um->user_meta_data)
            continue;
        blob = um->user_meta_data;
        if (nblobs++ == 0)
            mj_kv_begin_array(w, "customMessage");
        msg = g_strndup(blob->message ? (const gchar *)blob->message : "", blob->size);
        mj_string(w, msg);
        g_free(msg);
    }
    if (nblobs)
        mj_end_array(w);
    mj_end_object(w);
    return mj_finish(w);
}
