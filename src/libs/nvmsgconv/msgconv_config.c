/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * msgconv key-value config ([sensorN] / [placeN] / [analyticsN]).
 *
 * Contract: DeepStream nvmsgconv config file (deepstream-test4
 * dstest4_msgconv_config.txt; Apache-2.0 upstream parser
 * src/utils/nvmsgconv/deepstream_schema/deepstream_schema.cpp):
 *   - group name = prefix + unsigned id; a group without a numeric id or a
 *     repeated id is an error; unknown groups / keys are ignored;
 *   - groups without enable=true are skipped;
 *   - location = lat;lon;alt, coordinate = x;y;z (exactly three doubles).
 */
#include "msgconv_priv.h"

#include <stdio.h>
#include <string.h>

#define GROUP_SENSOR "sensor"
#define GROUP_PLACE "place"
#define GROUP_ANALYTICS "analytics"

static void sensor_free(gpointer p)
{
    MsgconvSensor *s = p;
    g_free(s->id);
    g_free(s->type);
    g_free(s->desc);
    g_free(s);
}

static void place_free(gpointer p)
{
    MsgconvPlace *pl = p;
    g_free(pl->id);
    g_free(pl->name);
    g_free(pl->type);
    for (guint i = 0; i < G_N_ELEMENTS(pl->subField); i++)
        g_free(pl->subField[i]);
    g_free(pl);
}

static void analytics_free(gpointer p)
{
    MsgconvAnalytics *a = p;
    g_free(a->id);
    g_free(a->desc);
    g_free(a->source);
    g_free(a->version);
    g_free(a);
}

MsgconvCfg *msgconv_cfg_new(void)
{
    MsgconvCfg *cfg = g_new0(MsgconvCfg, 1);
    cfg->sensors = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, sensor_free);
    cfg->places = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, place_free);
    cfg->analytics = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, analytics_free);
    return cfg;
}

void msgconv_cfg_free(MsgconvCfg *cfg)
{
    if (!cfg)
        return;
    g_hash_table_destroy(cfg->sensors);
    g_hash_table_destroy(cfg->places);
    g_hash_table_destroy(cfg->analytics);
    g_free(cfg);
}

const MsgconvSensor *msgconv_cfg_sensor(const MsgconvCfg *cfg, gint id)
{
    return cfg ? g_hash_table_lookup(cfg->sensors, GINT_TO_POINTER(id)) : NULL;
}

const MsgconvPlace *msgconv_cfg_place(const MsgconvCfg *cfg, gint id)
{
    return cfg ? g_hash_table_lookup(cfg->places, GINT_TO_POINTER(id)) : NULL;
}

const MsgconvAnalytics *msgconv_cfg_analytics(const MsgconvCfg *cfg, gint id)
{
    return cfg ? g_hash_table_lookup(cfg->analytics, GINT_TO_POINTER(id)) : NULL;
}

/* "<prefix><unsigned>" with nothing trailing -> id. */
static gboolean group_id(const gchar *group, const gchar *prefix, gint *id)
{
    const gchar *num = group + strlen(prefix);
    gchar *end = NULL;
    guint64 v;

    if (!g_ascii_isdigit(*num))
        return FALSE;
    v = g_ascii_strtoull(num, &end, 10);
    if (!end || *end != '\0' || v > G_MAXINT)
        return FALSE;
    *id = (gint)v;
    return TRUE;
}

static gboolean get_triple(GKeyFile *kf, const gchar *group, const gchar *key, gdouble out[3])
{
    GError *err = NULL;
    gsize n = 0;
    gdouble *v = g_key_file_get_double_list(kf, group, key, &n, &err);

    if (err || !v || n != 3) {
        g_message("nvmsgconv: [%s] %s must be three ';'-separated numbers", group, key);
        g_clear_error(&err);
        g_free(v);
        return FALSE;
    }
    memcpy(out, v, 3 * sizeof *v);
    g_free(v);
    return TRUE;
}

static gboolean get_str(GKeyFile *kf, const gchar *group, const gchar *key, gchar **out)
{
    GError *err = NULL;
    gchar *v = g_key_file_get_string(kf, group, key, &err);
    if (err) {
        g_message("nvmsgconv: [%s] %s: %s", group, key, err->message);
        g_clear_error(&err);
        return FALSE;
    }
    g_free(*out);
    *out = v;
    return TRUE;
}

static gboolean group_enabled(GKeyFile *kf, const gchar *group)
{
    GError *err = NULL;
    gboolean on = g_key_file_get_boolean(kf, group, "enable", &err);
    g_clear_error(&err);
    return on;
}

static gboolean parse_sensor(MsgconvCfg *cfg, GKeyFile *kf, const gchar *group, gint id)
{
    MsgconvSensor *s;
    gchar **keys;
    gboolean ok = TRUE;

    if (!group_enabled(kf, group))
        return TRUE;
    s = g_new0(MsgconvSensor, 1);
    keys = g_key_file_get_keys(kf, group, NULL, NULL);
    for (gchar **k = keys; ok && k && *k; k++) {
        if (!g_strcmp0(*k, "enable"))
            continue;
        else if (!g_strcmp0(*k, "id"))
            ok = get_str(kf, group, *k, &s->id);
        else if (!g_strcmp0(*k, "type"))
            ok = get_str(kf, group, *k, &s->type);
        else if (!g_strcmp0(*k, "description"))
            ok = get_str(kf, group, *k, &s->desc);
        else if (!g_strcmp0(*k, "location"))
            ok = get_triple(kf, group, *k, s->location);
        else if (!g_strcmp0(*k, "coordinate"))
            ok = get_triple(kf, group, *k, s->coordinate);
        else
            g_message("nvmsgconv: unknown key %s for group [%s]", *k, group);
    }
    g_strfreev(keys);
    if (!ok) {
        sensor_free(s);
        return FALSE;
    }
    g_hash_table_insert(cfg->sensors, GINT_TO_POINTER(id), s);
    return TRUE;
}

static gboolean parse_place(MsgconvCfg *cfg, GKeyFile *kf, const gchar *group, gint id)
{
    MsgconvPlace *p;
    gchar **keys;
    gboolean ok = TRUE;

    if (!group_enabled(kf, group))
        return TRUE;
    p = g_new0(MsgconvPlace, 1);
    keys = g_key_file_get_keys(kf, group, NULL, NULL);
    for (gchar **k = keys; ok && k && *k; k++) {
        if (!g_strcmp0(*k, "enable"))
            continue;
        else if (!g_strcmp0(*k, "id"))
            ok = get_str(kf, group, *k, &p->id);
        else if (!g_strcmp0(*k, "type"))
            ok = get_str(kf, group, *k, &p->type);
        else if (!g_strcmp0(*k, "name"))
            ok = get_str(kf, group, *k, &p->name);
        else if (!g_strcmp0(*k, "location"))
            ok = get_triple(kf, group, *k, p->location);
        else if (!g_strcmp0(*k, "coordinate"))
            ok = get_triple(kf, group, *k, p->coordinate);
        else if (!g_strcmp0(*k, "place-sub-field1"))
            ok = get_str(kf, group, *k, &p->subField[0]);
        else if (!g_strcmp0(*k, "place-sub-field2"))
            ok = get_str(kf, group, *k, &p->subField[1]);
        else if (!g_strcmp0(*k, "place-sub-field3"))
            ok = get_str(kf, group, *k, &p->subField[2]);
        else
            g_message("nvmsgconv: unknown key %s for group [%s]", *k, group);
    }
    g_strfreev(keys);
    if (!ok) {
        place_free(p);
        return FALSE;
    }
    g_hash_table_insert(cfg->places, GINT_TO_POINTER(id), p);
    return TRUE;
}

static gboolean parse_analytics(MsgconvCfg *cfg, GKeyFile *kf, const gchar *group, gint id)
{
    MsgconvAnalytics *a;
    gchar **keys;
    gboolean ok = TRUE;

    if (!group_enabled(kf, group))
        return TRUE;
    a = g_new0(MsgconvAnalytics, 1);
    keys = g_key_file_get_keys(kf, group, NULL, NULL);
    for (gchar **k = keys; ok && k && *k; k++) {
        if (!g_strcmp0(*k, "enable"))
            continue;
        else if (!g_strcmp0(*k, "id"))
            ok = get_str(kf, group, *k, &a->id);
        else if (!g_strcmp0(*k, "source"))
            ok = get_str(kf, group, *k, &a->source);
        else if (!g_strcmp0(*k, "description"))
            ok = get_str(kf, group, *k, &a->desc);
        else if (!g_strcmp0(*k, "version"))
            ok = get_str(kf, group, *k, &a->version);
        else
            g_message("nvmsgconv: unknown key %s for group [%s]", *k, group);
    }
    g_strfreev(keys);
    if (!ok) {
        analytics_free(a);
        return FALSE;
    }
    g_hash_table_insert(cfg->analytics, GINT_TO_POINTER(id), a);
    return TRUE;
}

gboolean msgconv_cfg_load_keyfile(MsgconvCfg *cfg, GKeyFile *kf)
{
    gchar **groups;
    gboolean ok = TRUE;

    groups = g_key_file_get_groups(kf, NULL);
    for (gchar **g = groups; ok && g && *g; g++) {
        const gchar *prefix = NULL;
        GHashTable *table = NULL;
        gint id = -1;

        if (g_str_has_prefix(*g, GROUP_SENSOR)) {
            prefix = GROUP_SENSOR;
            table = cfg->sensors;
        }
        else if (g_str_has_prefix(*g, GROUP_PLACE)) {
            prefix = GROUP_PLACE;
            table = cfg->places;
        }
        else if (g_str_has_prefix(*g, GROUP_ANALYTICS)) {
            prefix = GROUP_ANALYTICS;
            table = cfg->analytics;
        }
        else {
            g_message("nvmsgconv: unknown group [%s]", *g);
            continue;
        }
        if (!group_id(*g, prefix, &id)) {
            g_message("nvmsgconv: wrong %s group name [%s]", prefix, *g);
            ok = FALSE;
            break;
        }
        if (g_hash_table_contains(table, GINT_TO_POINTER(id))) {
            g_message("nvmsgconv: duplicate entries for [%s]", *g);
            ok = FALSE;
            break;
        }
        if (table == cfg->sensors)
            ok = parse_sensor(cfg, kf, *g, id);
        else if (table == cfg->places)
            ok = parse_place(cfg, kf, *g, id);
        else
            ok = parse_analytics(cfg, kf, *g, id);
        if (!ok)
            g_message("nvmsgconv: failed to parse group [%s]", *g);
    }
    g_strfreev(groups);
    return ok;
}

gboolean msgconv_cfg_load_key_value(MsgconvCfg *cfg, const gchar *file)
{
    GKeyFile *kf = g_key_file_new();
    GError *err = NULL;
    gboolean ok;

    if (!g_key_file_load_from_file(kf, file, G_KEY_FILE_NONE, &err)) {
        g_message("nvmsgconv: failed to load %s: %s", file, err ? err->message : "?");
        g_clear_error(&err);
        g_key_file_free(kf);
        return FALSE;
    }
    ok = msgconv_cfg_load_keyfile(cfg, kf);
    g_key_file_free(kf);
    return ok;
}
