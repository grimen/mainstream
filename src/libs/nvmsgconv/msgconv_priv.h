/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Private to libnvds_msgconv: msgconv config tables, a small JSON writer
 * (GString, or JsonBuilder when json-glib is present) and the DeepStream
 * full-schema (mdsversion 1.0) generators.
 */
#ifndef MAINSTREAM_MSGCONV_PRIV_H
#define MAINSTREAM_MSGCONV_PRIV_H

#include "nvdsmeta.h"
#include "nvdsmeta_schema.h"
#include <glib.h>

G_BEGIN_DECLS

/* ---- msgconv config: [sensorN] / [placeN] / [analyticsN] ---- */

typedef struct {
    gchar *id;
    gchar *type;
    gchar *desc;
    gdouble location[3];   /* lat;lon;alt */
    gdouble coordinate[3]; /* x;y;z */
} MsgconvSensor;

typedef struct {
    gchar *id;
    gchar *name;
    gchar *type;
    gdouble location[3];
    gdouble coordinate[3];
    gchar *subField[3]; /* place-sub-field1..3 */
} MsgconvPlace;

typedef struct {
    gchar *id;
    gchar *desc;
    gchar *source;
    gchar *version;
} MsgconvAnalytics;

typedef struct {
    GHashTable *sensors;   /* GINT_TO_POINTER(N) -> MsgconvSensor* */
    GHashTable *places;    /* GINT_TO_POINTER(N) -> MsgconvPlace* */
    GHashTable *analytics; /* GINT_TO_POINTER(N) -> MsgconvAnalytics* */
} MsgconvCfg;

MsgconvCfg *msgconv_cfg_new(void);
void msgconv_cfg_free(MsgconvCfg *cfg);
/* GKeyFile msgconv config (deepstream-test4 dstest4_msgconv_config.txt shape). */
gboolean msgconv_cfg_load_key_value(MsgconvCfg *cfg, const gchar *file);
/* Same groups/keys as the key-value format, already loaded into @kf. */
gboolean msgconv_cfg_load_keyfile(MsgconvCfg *cfg, GKeyFile *kf);
/* YAML twin of the key-value format (sensorN / placeN / analyticsN maps). */
gboolean msgconv_cfg_load_yaml(MsgconvCfg *cfg, const gchar *file);
const MsgconvSensor *msgconv_cfg_sensor(const MsgconvCfg *cfg, gint id);
const MsgconvPlace *msgconv_cfg_place(const MsgconvCfg *cfg, gint id);
const MsgconvAnalytics *msgconv_cfg_analytics(const MsgconvCfg *cfg, gint id);

/* ---- JSON writer (streaming; keys in insertion order) ---- */

typedef struct MsgconvJson MsgconvJson;

MsgconvJson *mj_new(void);
/* Returns the document (g_free) and frees the writer. */
gchar *mj_finish(MsgconvJson *w);
void mj_begin_object(MsgconvJson *w);
void mj_end_object(MsgconvJson *w);
void mj_begin_array(MsgconvJson *w);
void mj_end_array(MsgconvJson *w);
void mj_key(MsgconvJson *w, const gchar *key);
void mj_string(MsgconvJson *w, const gchar *v); /* NULL -> null */
void mj_int(MsgconvJson *w, gint64 v);
void mj_double(MsgconvJson *w, gdouble v); /* non-finite -> null */
void mj_null(MsgconvJson *w);

static inline void mj_kv_string(MsgconvJson *w, const gchar *k, const gchar *v)
{
    mj_key(w, k);
    mj_string(w, v);
}
static inline void mj_kv_int(MsgconvJson *w, const gchar *k, gint64 v)
{
    mj_key(w, k);
    mj_int(w, v);
}
static inline void mj_kv_double(MsgconvJson *w, const gchar *k, gdouble v)
{
    mj_key(w, k);
    mj_double(w, v);
}
static inline void mj_kv_begin_object(MsgconvJson *w, const gchar *k)
{
    mj_key(w, k);
    mj_begin_object(w);
}
static inline void mj_kv_begin_array(MsgconvJson *w, const gchar *k)
{
    mj_key(w, k);
    mj_begin_array(w);
}

#ifndef MAINSTREAM_HAVE_JSON_GLIB
/* RFC 8259 string body escaping (no surrounding quotes). */
void msgconv_json_escape(GString *out, const gchar *s);
#endif

/* ---- DeepStream full schema (NVDS_PAYLOAD_DEEPSTREAM) ---- */

/* nvds_msg2p_generate: NvDsEventMsgMeta + config -> mdsversion 1.0 JSON. */
gchar *msgconv_full_from_event(const MsgconvCfg *cfg, const NvDsEventMsgMeta *meta);
/* nvds_msg2p_generate_new (msg2p-newapi): frame + object meta -> JSON. */
gchar *msgconv_full_from_dsmeta(const MsgconvCfg *cfg, const NvDsFrameMeta *frame,
                                const NvDsObjectMeta *obj);

G_END_DECLS

#endif
