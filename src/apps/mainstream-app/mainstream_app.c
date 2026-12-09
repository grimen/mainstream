/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * deepstream-app compatible runtime.
 *
 * Reads the deepstream-app config (INI .txt, or YAML with the same groups)
 * and builds the deepstream-app graph from OUR gst factories:
 *
 *   [sourceN] nvurisrcbin ×N → nvstreammux → [primary-gie] nvinfer →
 *   [tracker] nvtracker → [secondary-gieN] nvinfer (process-mode 2) →
 *   [tiled-display] nvmultistreamtiler → [osd] nvdsosd → tee →
 *   [sinkN] queue → fakesink | nveglglessink | encode → file
 *
 * Semantics follow the Apache deepstream-app sources (config parser, sink
 * bin, perf, main loop): groups are built only with enable=1, [sourceN]
 * type=3 expands num-sources ('%d' in the uri → index), relative file://
 * URIs and model/config paths resolve against the config file's
 * directory, and a config error fails the run instead of being ignored.
 *
 * Legacy YAML shape: a config with no [sourceN] groups and no
 * csv-file-path (test1-style `source: uri:` / `source-list: list:` or
 * no source at all) keeps the legacy test5-shaped behaviour: groups count as enabled
 * without an `enable` key, tracker/tiler/osd/pgie are always built, and
 * a generated videotestsrc clip is used when there is no source uri.
 * mainstream patch (patches/kitti-track-output.patch): write tracked KITTI output for the upstream key.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "mainstream_app.h"
#include "mainstream_app_priv.h"

#include "gstnvdsmeta.h"
#include "gst-nvevent.h"
#include "nvbufsurface.h"
#include "nvds_tracker_meta.h"
#include "nvdsmeta_schema.h"

#include <glib-unix.h>
#include <dlfcn.h>
#include <gst/gst.h>

#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>

#define DEFAULT_NUM_BUFFERS 8
#define DEFAULT_PERF_INTERVAL_SEC 5
#define MAX_SOURCES 1024 /* deepstream-app MAX_SOURCE_BINS */

/* NvDsSourceType / NvDsSinkType numbering (deepstream_sources.h, deepstream_sinks.h). */
enum {
    SRC_GENERATED = 0,
    SRC_CAMERA_V4L2 = 1,
    SRC_URI = 2,
    SRC_URI_MULTIPLE = 3,
    SRC_RTSP = 4,
};
enum {
    SINK_FAKE = 1,
    SINK_RENDER_EGL = 2,
    SINK_ENCODE_FILE = 3,
    SINK_MSG_CONV_BROKER = 6,
};

typedef struct {
    gchar *group; /* key-file group with this source's keys, or NULL */
    gchar *uri;
    gint type;
} MsSource;

typedef struct {
    gchar *group;
    gint type;
} MsSink;

typedef struct {
    gchar *cfg_path; /* canonical absolute path */
    GKeyFile *kf;
    gboolean legacy;
    GPtrArray *sources; /* MsSource* */
    GPtrArray *sinks;   /* MsSink* */
    GPtrArray *sgies;   /* gchar* group names */
    guint perf_interval_sec;
    gboolean file_loop;
    gchar *kitti_dir;
    gboolean kitti_track;
} MsConfig;

typedef struct {
    GstElement *mux;
    guint index;
} MsSrcLink;

typedef struct {
    MsConfig cfg;
    GstElement *pipeline;
    GstElement *mux;
    GstElement *tiler;
    GMainLoop *loop;
    MainstreamAppStats *stats;
    MsSrcLink *links;
    guint nsrc;
    int rc;
    gboolean quit_by_user;
    /* [application] enable-perf-measurement (deepstream_perf.c shape) */
    GMutex perf_lock;
    guint *perf_cnt;
    guint64 *perf_total;
    gint64 *perf_start;
    guint perf_reports;
    guint perf_timer;
    /* runtime keys */
    guint stdin_watch;
    gboolean tio_saved;
    struct termios tio;
} MsApp;

/* ------------------------------------------------------------------ */
/* key-file helpers                                                   */

static gchar *kf_str(GKeyFile *kf, const char *g, const char *k)
{
    gchar *v = g_key_file_get_string(kf, g, k, NULL);
    if (v)
        g_strstrip(v);
    return v;
}

static gboolean parse_int(const char *s, gint64 *out)
{
    gchar *end = NULL;
    if (!s || !s[0])
        return FALSE;
    if (!g_ascii_strcasecmp(s, "true") || !g_ascii_strcasecmp(s, "yes")) {
        *out = 1;
        return TRUE;
    }
    if (!g_ascii_strcasecmp(s, "false") || !g_ascii_strcasecmp(s, "no")) {
        *out = 0;
        return TRUE;
    }
    *out = g_ascii_strtoll(s, &end, 0);
    return end && end != s && *end == '\0';
}

static gint kf_int(GKeyFile *kf, const char *g, const char *k, gint def)
{
    gchar *v = kf_str(kf, g, k);
    gint64 n = def;
    if (v && !parse_int(v, &n)) {
        g_printerr("** WARN: [%s] %s=%s is not an integer, using %d\n", g, k, v, def);
        n = def;
    }
    g_free(v);
    return (gint)n;
}

/* deepstream-app: a group is built only with enable=1. Legacy YAML:
 * a present group without an enable key counts as enabled. */
static gboolean group_enabled(const MsConfig *c, const char *g)
{
    if (!g_key_file_has_group(c->kf, g))
        return FALSE;
    if (!g_key_file_has_key(c->kf, g, "enable", NULL))
        return c->legacy;
    return kf_int(c->kf, g, "enable", 0) != 0;
}

/* Legacy: a missing group keeps the legacy test5-shaped element. */
static gboolean stage_enabled(const MsConfig *c, const char *g)
{
    if (c->legacy && !g_key_file_has_group(c->kf, g))
        return TRUE;
    return group_enabled(c, g);
}

/* "<prefix>" followed by only digits (optionally none when allow_bare). */
static gboolean is_indexed_group(const char *g, const char *prefix, gboolean allow_bare)
{
    size_t n = strlen(prefix);
    const char *p;
    if (strncmp(g, prefix, n) != 0)
        return FALSE;
    p = g + n;
    if (!*p)
        return allow_bare;
    for (; *p; p++)
        if (!g_ascii_isdigit(*p))
            return FALSE;
    return TRUE;
}

/* mainstream change: frozen configs name
 * /opt/nvidia/deepstream/deepstream and /workspace. MAINSTREAM_SAMPLE_ROOT and
 * MAINSTREAM_WORKSPACE rewrite those prefixes. The config bytes stay unchanged. */
static gchar *rewrite_one_prefix(gchar *path, const char *prefix, const char *env)
{
    const char *root = g_getenv(env);
    size_t n;
    gchar *out;
    if (!path || !root || !root[0])
        return path;
    n = strlen(prefix);
    if (strncmp(path, prefix, n) != 0)
        return path;
    if (path[n] != 0 && path[n] != '/')
        return path;
    out = path[n] == 0 ? g_strdup(root) : g_build_filename(root, path + n + 1, NULL);
    g_free(path);
    return out;
}

static gchar *remap_sample_root(gchar *path)
{
    path = rewrite_one_prefix(path, "/opt/nvidia/deepstream/deepstream", "MAINSTREAM_SAMPLE_ROOT");
    return rewrite_one_prefix(path, "/workspace", "MAINSTREAM_WORKSPACE");
}

/* get_absolute_file_path(): absolute stays, relative joins the config dir. */
static gchar *resolve_path(const MsConfig *c, const char *val)
{
    gchar *dir, *abs;
    if (!val || !val[0])
        return g_strdup(val);
    if (g_path_is_absolute(val))
        return remap_sample_root(g_strdup(val));
    dir = g_path_get_dirname(c->cfg_path);
    abs = g_build_filename(dir, val, NULL);
    g_free(dir);
    return abs;
}

static gchar *resolve_uri(const MsConfig *c, const char *uri)
{
    gchar *p, *u;
    if (!uri || !g_str_has_prefix(uri, "file://"))
        return g_strdup(uri);
    p = resolve_path(c, uri + 7);
    u = g_strdup_printf("file://%s", p);
    g_free(p);
    return u;
}

/* type=3 uri template: '%d' → index (other text untouched; never a printf format). */
static gchar *expand_uri(const char *tmpl, guint index)
{
    gchar **parts = g_strsplit(tmpl, "%d", -1);
    gchar *idx = g_strdup_printf("%u", index);
    gchar *out = g_strjoinv(idx, parts);
    g_strfreev(parts);
    g_free(idx);
    return out;
}

/* -i value: a URI, or (deepstream-test5 -i) a file path. */
static gchar *input_to_uri(const char *in)
{
    gchar *abs, *u;
    if (strstr(in, "://"))
        return g_strdup(in);
    abs = g_canonicalize_filename(in, NULL);
    u = g_strdup_printf("file://%s", abs);
    g_free(abs);
    return u;
}

/* ------------------------------------------------------------------ */
/* config model                                                       */

static void source_free(gpointer p)
{
    MsSource *s = p;
    g_free(s->group);
    g_free(s->uri);
    g_free(s);
}

static void sink_free(gpointer p)
{
    MsSink *s = p;
    g_free(s->group);
    g_free(s);
}

static void add_source(MsConfig *c, const char *group, gint type, gchar *uri_owned)
{
    MsSource *s = g_new0(MsSource, 1);
    s->group = g_strdup(group);
    s->type = type;
    s->uri = uri_owned;
    g_ptr_array_add(c->sources, s);
}

/* YAML source: csv-file-path (deepstream_app_config_parser_yaml.cpp): the first
 * non-comment line is the header; each further line is one source whose keys
 * are the header names. Rows become key-file groups "sourceN". */
static gboolean expand_csv(MsConfig *c, GError **err)
{
    gchar *csv, *path, *data = NULL;
    gchar **lines;
    gchar **headers = NULL;
    guint next = 0;
    gboolean ok = TRUE;

    csv = kf_str(c->kf, "source", "csv-file-path");
    if (!csv)
        return TRUE;
    path = resolve_path(c, csv);
    g_free(csv);
    if (!g_file_get_contents(path, &data, NULL, err)) {
        g_prefix_error(err, "source csv-file-path: ");
        g_free(path);
        return FALSE;
    }
    lines = g_strsplit(data, "\n", -1);
    for (gchar **l = lines; *l; l++) {
        gchar *line = g_strstrip(*l);
        gchar **vals;
        gchar *group;
        if (!line[0] || line[0] == '#')
            continue;
        if (!headers) {
            headers = g_strsplit(line, ",", -1);
            continue;
        }
        vals = g_strsplit(line, ",", -1);
        if (g_strv_length(vals) != g_strv_length(headers)) {
            g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_PARSE,
                        "%s: row '%s' has %u fields, header has %u", path, line,
                        g_strv_length(vals), g_strv_length(headers));
            g_strfreev(vals);
            ok = FALSE;
            break;
        }
        do {
            group = g_strdup_printf("source%u", next++);
            if (!g_key_file_has_group(c->kf, group))
                break;
            g_free(group);
        } while (TRUE);
        for (guint i = 0; headers[i]; i++)
            g_key_file_set_value(c->kf, group, g_strstrip(headers[i]), g_strstrip(vals[i]));
        g_free(group);
        g_strfreev(vals);
    }
    g_strfreev(headers);
    g_strfreev(lines);
    g_free(data);
    g_free(path);
    return ok;
}

static gboolean config_has_ds_sources(const MsConfig *c)
{
    gchar **groups = g_key_file_get_groups(c->kf, NULL);
    gboolean found = FALSE;
    for (gchar **g = groups; *g && !found; g++)
        found = is_indexed_group(*g, "source", FALSE);
    g_strfreev(groups);
    return found;
}

static gboolean collect_legacy_sources(MsConfig *c, const char *input_uri)
{
    gchar *uri = NULL;
    gchar *list;

    list = kf_str(c->kf, "source-list", "list");
    if (!list)
        list = kf_str(c->kf, "source-list", "uri-list");
    if (list) {
        gchar **uris = g_strsplit(list, ";", -1);
        gint type = kf_int(c->kf, "source-attr-all", "type", SRC_URI);
        for (gchar **u = uris; *u; u++) {
            gchar *t = g_strstrip(*u);
            if (t[0])
                add_source(
                    c, g_key_file_has_group(c->kf, "source-attr-all") ? "source-attr-all" : NULL,
                    type, resolve_uri(c, t));
        }
        g_strfreev(uris);
        g_free(list);
        if (c->sources->len)
            return TRUE;
    }
    uri = kf_str(c->kf, "source", "uri");
    if (!uri || !uri[0]) {
        gchar *loc = kf_str(c->kf, "source", "location");
        g_free(uri);
        uri = NULL;
        if (loc && loc[0]) {
            if (strstr(loc, "://"))
                uri = g_strdup(loc);
            else {
                gchar *abs = resolve_path(c, loc);
                uri = g_strdup_printf("file://%s", abs);
                g_free(abs);
            }
        }
        g_free(loc);
    }
    if ((!uri || !uri[0]) && input_uri) {
        g_free(uri);
        uri = input_to_uri(input_uri);
    }
    if (uri && uri[0] && strcmp(uri, "videotest") != 0 && strcmp(uri, "generated") != 0) {
        gchar *r = resolve_uri(c, uri);
        add_source(c, g_key_file_has_group(c->kf, "source") ? "source" : NULL, SRC_URI, r);
    }
    else
        add_source(c, NULL, SRC_GENERATED, NULL);
    g_free(uri);
    return TRUE;
}

static gint gie_id(const MsConfig *c, const char *g)
{
    const char *k =
        g_key_file_has_key(c->kf, g, "gie-unique-id", NULL) ? "gie-unique-id" : "unique-id";
    return kf_int(c->kf, g, k, -1);
}

/* deepstream_app_config_parser.c: gie-unique-id must be unique across GIEs. */
static gboolean check_gie_ids(const MsConfig *c, GError **err)
{
    guint n = c->sgies->len + 1;
    gint *ids = g_new(gint, n);
    gboolean ok = TRUE;
    ids[0] = g_key_file_has_group(c->kf, "primary-gie") ? gie_id(c, "primary-gie") : -1;
    for (guint i = 1; i < n; i++)
        ids[i] = gie_id(c, g_ptr_array_index(c->sgies, i - 1));
    for (guint i = 0; i < n && ok; i++)
        for (guint j = i + 1; j < n && ok; j++)
            if (ids[i] >= 0 && ids[i] == ids[j]) {
                g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
                            "Non unique gie id %d found", ids[i]);
                ok = FALSE;
            }
    g_free(ids);
    return ok;
}

static gboolean config_load(MsConfig *c, const char *path, const char *input_uri, GError **err)
{
    gchar **groups;
    gboolean ok = TRUE;
    guint n_before;

    c->sources = g_ptr_array_new_with_free_func(source_free);
    c->sinks = g_ptr_array_new_with_free_func(sink_free);
    c->sgies = g_ptr_array_new_with_free_func(g_free);
    c->kf = g_key_file_new();
    c->cfg_path = g_canonicalize_filename(path, NULL);

    if (!g_file_test(c->cfg_path, G_FILE_TEST_IS_REGULAR)) {
        g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_NOENT, "cannot open config file '%s'", path);
        return FALSE;
    }
    if (g_str_has_suffix(path, ".yml") || g_str_has_suffix(path, ".yaml")) {
        if (!ms_app_yaml_load(c->cfg_path, c->kf, err) || !expand_csv(c, err))
            return FALSE;
    }
    else if (!g_key_file_load_from_file(c->kf, c->cfg_path, G_KEY_FILE_NONE, err)) {
        g_prefix_error(err, "%s: ", path);
        return FALSE;
    }

    c->legacy = !config_has_ds_sources(c);

    if (kf_int(c->kf, "application", "enable-perf-measurement", 0)) {
        gint iv = kf_int(c->kf, "application", "perf-measurement-interval-sec",
                         DEFAULT_PERF_INTERVAL_SEC);
        c->perf_interval_sec = iv > 0 ? (guint)iv : DEFAULT_PERF_INTERVAL_SEC;
    }
    c->file_loop = kf_int(c->kf, "tests", "file-loop", 0) != 0;
    c->kitti_dir = kf_str(c->kf, "application", "gie-kitti-output-dir");
    if (!c->kitti_dir) {
        c->kitti_dir = kf_str(c->kf, "application", "kitti-track-output-dir");
        c->kitti_track = c->kitti_dir != NULL;
    }
    if (c->kitti_dir && c->kitti_dir[0] && !g_path_is_absolute(c->kitti_dir)) {
        gchar *cfg_dir = g_path_get_dirname(c->cfg_path);
        gchar *absolute = g_build_filename(cfg_dir, c->kitti_dir, NULL);
        g_free(cfg_dir);
        g_free(c->kitti_dir);
        c->kitti_dir = absolute;
    }

    groups = g_key_file_get_groups(c->kf, NULL);
    for (gchar **g = groups; *g; g++) {
        if (is_indexed_group(*g, "source", FALSE)) {
            gint type;
            if (!group_enabled(c, *g))
                continue;
            if (c->sources->len >= MAX_SOURCES) {
                g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
                            "App supports max %d sources", MAX_SOURCES);
                ok = FALSE;
                break;
            }
            type = kf_int(c->kf, *g, "type", 0);
            if (type != SRC_URI && type != SRC_URI_MULTIPLE && type != SRC_RTSP) {
                g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
                            "[%s] type=%d is not supported (supported: 2=URI, 3=URI_MULTIPLE, "
                            "4=RTSP)",
                            *g, type);
                ok = FALSE;
                break;
            }
            {
                gchar *u = kf_str(c->kf, *g, "uri");
                add_source(c, *g, type, resolve_uri(c, u));
                g_free(u);
            }
        }
        else if (is_indexed_group(*g, "sink", TRUE)) {
            MsSink *s;
            if (!group_enabled(c, *g))
                continue;
            s = g_new0(MsSink, 1);
            s->group = g_strdup(*g);
            s->type = kf_int(c->kf, *g, "type", c->legacy ? SINK_FAKE : 0);
            g_ptr_array_add(c->sinks, s);
        }
        else if (is_indexed_group(*g, "secondary-gie", FALSE)) {
            if (group_enabled(c, *g))
                g_ptr_array_add(c->sgies, g_strdup(*g));
        }
    }
    g_strfreev(groups);
    if (!ok || !check_gie_ids(c, err))
        return FALSE;

    if (c->legacy)
        return collect_legacy_sources(c, input_uri);

    /* deepstream_app_main.c: -i fills source0's uri before the config is
     * parsed, so a uri in the config wins. */
    if (input_uri && c->sources->len) {
        MsSource *s0 = g_ptr_array_index(c->sources, 0);
        if (!s0->uri || !s0->uri[0]) {
            g_free(s0->uri);
            s0->uri = input_to_uri(input_uri);
        }
    }
    /* type=3 URI_MULTIPLE: num-sources copies appended after all groups. */
    n_before = c->sources->len;
    for (guint i = 0; i < n_before; i++) {
        MsSource *s = g_ptr_array_index(c->sources, i);
        gint num;
        gchar *tmpl;
        if (s->type != SRC_URI_MULTIPLE)
            continue;
        num = kf_int(c->kf, s->group, "num-sources", 1);
        tmpl = s->uri ? g_strdup(s->uri) : g_strdup("");
        for (gint j = 1; j < num; j++) {
            if (c->sources->len >= MAX_SOURCES) {
                g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
                            "App supports max %d sources", MAX_SOURCES);
                g_free(tmpl);
                return FALSE;
            }
            add_source(c, s->group, SRC_URI, expand_uri(tmpl, (guint)j));
        }
        s = g_ptr_array_index(c->sources, i); /* array may have grown */
        g_free(s->uri);
        s->uri = expand_uri(tmpl, 0);
        s->type = SRC_URI;
        g_free(tmpl);
    }
    for (guint i = 0; i < c->sources->len; i++) {
        MsSource *s = g_ptr_array_index(c->sources, i);
        if (!s->uri || !s->uri[0]) {
            g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
                        "[%s] has no uri (set uri= or pass -i)", s->group);
            return FALSE;
        }
    }
    if (!c->sources->len) {
        g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
                    "no enabled [sourceN] group");
        return FALSE;
    }
    return TRUE;
}

static void config_clear(MsConfig *c)
{
    if (c->sources)
        g_ptr_array_free(c->sources, TRUE);
    if (c->sinks)
        g_ptr_array_free(c->sinks, TRUE);
    if (c->sgies)
        g_ptr_array_free(c->sgies, TRUE);
    if (c->kf)
        g_key_file_free(c->kf);
    g_free(c->cfg_path);
    g_free(c->kitti_dir);
    memset(c, 0, sizeof *c);
}

/* ------------------------------------------------------------------ */
/* config keys → element properties                                   */

typedef struct {
    const char *key;
    const char *prop;
} MsAlias;

/* deepstream_config_file_parser.c key names → element property names */
static const MsAlias GIE_ALIASES[] = {{"config-file", "config-file-path"},
                                      {"gie-unique-id", "unique-id"},
                                      {"operate-on-gie-id", "infer-on-gie-id"},
                                      {"operate-on-class-ids", "infer-on-class-ids"},
                                      {NULL, NULL}};
static const MsAlias MUX_ALIASES[] = {{"attach-sys-ts-as-ntp", "attach-sys-ts"}, {NULL, NULL}};
static const MsAlias OSD_ALIASES[] = {{"show-clock", "display-clock"},
                                      {"clock-text-size", "clock-font-size"},
                                      {"clock-x-offset", "x-clock-offset"},
                                      {"clock-y-offset", "y-clock-offset"},
                                      {"font", "clock-font"},
                                      {NULL, NULL}};
static const MsAlias RENDER_ALIASES[] = {{"width", "window-width"},
                                         {"height", "window-height"},
                                         {"offset-x", "window-x"},
                                         {"offset-y", "window-y"},
                                         {NULL, NULL}};

/* Keys the app itself consumes (never element properties). */
static const char *const APP_KEYS[] = {"enable",      "type",           "plugin-type", "uri",
                                       "num-sources", "labelfile-path", "source-id",   NULL};

static gboolean is_path_prop(const char *p)
{
    return !strcmp(p, "config-file-path") || !strcmp(p, "model-engine-file") ||
           !strcmp(p, "ll-lib-file") || !strcmp(p, "ll-config-file") || !strcmp(p, "location");
}

/* "r;g;b;a" (0..1) → 0xRRGGBBFF like deepstream_osd_bin.c */
static gchar *osd_color(const char *v)
{
    gchar **p = g_strsplit(v, ";", -1);
    guint c = 0xFF;
    for (guint i = 0; i < 3 && p[i]; i++) {
        gdouble d = g_ascii_strtod(p[i], NULL);
        c |= (((guint)(d * 255)) & 0xFF) << (24 - 8 * i);
    }
    g_strfreev(p);
    return g_strdup_printf("%u", c);
}

static void apply_group(const MsConfig *c, GstElement *el, const char *group,
                        const MsAlias *aliases)
{
    gchar **keys;
    GObjectClass *klass;

    if (!el || !group || !g_key_file_has_group(c->kf, group))
        return;
    klass = G_OBJECT_GET_CLASS(el);
    keys = g_key_file_get_keys(c->kf, group, NULL, NULL);
    for (gchar **k = keys; k && *k; k++) {
        const char *prop = *k;
        GParamSpec *ps;
        gchar *val;
        gboolean skip = FALSE;

        for (const char *const *a = APP_KEYS; *a; a++)
            skip = skip || !strcmp(*a, *k);
        if (skip)
            continue;
        for (const MsAlias *a = aliases; a && a->key; a++)
            if (!strcmp(a->key, *k))
                prop = a->prop;
        ps = g_object_class_find_property(klass, prop);
        if (!ps || !(ps->flags & G_PARAM_WRITABLE))
            continue;
        val = kf_str(c->kf, group, *k);
        if (!val)
            continue;
        if (is_path_prop(prop)) {
            gchar *abs = resolve_path(c, val);
            g_free(val);
            val = abs;
        }
        else if (!strcmp(prop, "infer-on-class-ids")) {
            g_strdelimit(val, ";", ':');
        }
        else if (!strcmp(prop, "clock-color")) {
            gchar *packed = osd_color(val);
            g_free(val);
            val = packed;
        }
        if (G_PARAM_SPEC_VALUE_TYPE(ps) == G_TYPE_BOOLEAN) {
            gint64 b = 0;
            if (parse_int(val, &b))
                g_object_set(el, prop, b != 0, NULL);
        }
        else {
            gst_util_set_object_arg(G_OBJECT(el), prop, val);
        }
        g_free(val);
    }
    g_strfreev(keys);
}

/* ------------------------------------------------------------------ */
/* graph                                                              */

static GstElement *make_el(const char *factory, const char *name, GError **err)
{
    GstElement *e = gst_element_factory_make(factory, name);
    if (!e)
        g_set_error(err, GST_CORE_ERROR, GST_CORE_ERROR_MISSING_PLUGIN,
                    "failed to create element '%s' (%s)", name ? name : factory, factory);
    return e;
}

static gboolean link_to_mux(GstPad *srcpad, GstElement *mux, guint index)
{
    gchar *name;
    GstPad *sink;
    GstPadLinkReturn lr;

    if (!srcpad || !mux)
        return FALSE;
    name = g_strdup_printf("sink_%u", index);
    sink = gst_element_request_pad_simple(mux, name);
    g_free(name);
    if (!sink)
        return FALSE;
    lr = gst_pad_link(srcpad, sink);
    gst_object_unref(sink);
    return GST_PAD_LINK_SUCCESSFUL(lr);
}

static void on_pad_added(GstElement *src, GstPad *pad, gpointer user)
{
    MsSrcLink *l = user;
    gchar *name;
    (void)src;
    if (!GST_PAD_IS_SRC(pad) || GST_PAD_IS_LINKED(pad))
        return;
    name = gst_pad_get_name(pad);
    if (name && !(g_str_has_prefix(name, "vsrc") || g_str_has_prefix(name, "src"))) {
        g_free(name);
        return;
    }
    g_free(name);
    if (!link_to_mux(pad, l->mux, l->index))
        g_printerr("** ERROR: source %u: link to streammux sink_%u failed\n", l->index, l->index);
}

static gboolean build_sources(MsApp *app, GError **err)
{
    MsConfig *c = &app->cfg;
    guint w = 0, h = 0;

    app->nsrc = c->sources->len;
    app->links = g_new0(MsSrcLink, app->nsrc);
    g_object_get(app->mux, "width", &w, "height", &h, NULL);

    for (guint i = 0; i < app->nsrc; i++) {
        MsSource *s = g_ptr_array_index(c->sources, i);
        gchar *name = g_strdup_printf("src_bin_%u", i);
        app->links[i].mux = app->mux;
        app->links[i].index = i;

        if (s->type == SRC_GENERATED) {
            GstElement *src = make_el("videotestsrc", name, err);
            GstElement *caps = make_el("capsfilter", "src_caps", err);
            gchar *caps_s;
            GstCaps *gc;
            GstPad *pad;
            g_free(name);
            if (!src || !caps)
                return FALSE;
            g_object_set(src, "num-buffers", DEFAULT_NUM_BUFFERS, "pattern", 18, "is-live", FALSE,
                         NULL);
            caps_s = g_strdup_printf("video/x-raw,format=NV12,width=%u,height=%u,framerate=30/1",
                                     w ? w : 320, h ? h : 240);
            gc = gst_caps_from_string(caps_s);
            g_object_set(caps, "caps", gc, NULL);
            gst_caps_unref(gc);
            g_free(caps_s);
            gst_bin_add_many(GST_BIN(app->pipeline), src, caps, NULL);
            if (!gst_element_link(src, caps)) {
                g_set_error(err, GST_CORE_ERROR, GST_CORE_ERROR_NEGOTIATION,
                            "link videotestsrc → capsfilter failed");
                return FALSE;
            }
            pad = gst_element_get_static_pad(caps, "src");
            if (!link_to_mux(pad, app->mux, i)) {
                gst_object_unref(pad);
                g_set_error(err, GST_CORE_ERROR, GST_CORE_ERROR_NEGOTIATION,
                            "link generated source → streammux failed");
                return FALSE;
            }
            gst_object_unref(pad);
            printf("mainstream-app: source %u: generated videotestsrc clip\n", i);
            continue;
        }

        {
            GstElement *src = make_el("nvurisrcbin", name, err);
            GObjectClass *k;
            g_free(name);
            if (!src)
                return FALSE;
            k = G_OBJECT_GET_CLASS(src);
            if (g_object_class_find_property(k, "disable-audio"))
                g_object_set(src, "disable-audio", TRUE, NULL);
            apply_group(c, src, s->group, NULL);
            g_object_set(src, "uri", s->uri, NULL);
            if (g_object_class_find_property(k, "source-id"))
                g_object_set(src, "source-id", (gint)i, NULL);
            if (c->file_loop && g_object_class_find_property(k, "file-loop"))
                g_object_set(src, "file-loop", TRUE, NULL);
            gst_bin_add(GST_BIN(app->pipeline), src);
            g_signal_connect(src, "pad-added", G_CALLBACK(on_pad_added), &app->links[i]);
            printf("mainstream-app: source %u: %s\n", i, s->uri);
        }
    }
    return TRUE;
}

static GstElement *make_gie(const MsConfig *c, const char *group, const char *name, GError **err)
{
    gint plugin = kf_int(c->kf, group, "plugin-type", 0);
    GstElement *gie = make_el(plugin == 1 ? "nvinferserver" : "nvinfer", name, err);
    if (gie)
        apply_group(c, gie, group, GIE_ALIASES);
    return gie;
}

/* Type-agnostic (int/uint/int64/enum) integer property set; absent → no-op. */
static void set_int_prop(GstElement *el, const char *prop, gint64 v)
{
    gchar *s;
    if (!g_object_class_find_property(G_OBJECT_GET_CLASS(el), prop))
        return;
    s = g_strdup_printf("%" G_GINT64_FORMAT, v);
    gst_util_set_object_arg(G_OBJECT(el), prop, s);
    g_free(s);
}

static const char *const ENC_SW[] = {NULL, "x264enc", "x265enc", "avenc_mpeg4"};
static const char *const ENC_HW[] = {NULL, "nvv4l2h264enc", "nvv4l2h265enc", NULL};
static const char *const PARSERS[] = {NULL, "h264parse", "h265parse", "mpeg4videoparse"};

/* deepstream_sink_bin.c create_encode_file_bin(): queue → nvvideoconvert →
 * caps(I420) → encoder → parser → mp4/mkv mux → filesink. */
static GstElement *build_encode_sink(const MsConfig *c, const char *group, guint idx, GError **err)
{
    gint codec = kf_int(c->kf, group, "codec", 0);
    gint container = kf_int(c->kf, group, "container", 0);
    gint enc_type = kf_int(c->kf, group, "enc-type", 0);
    gint bitrate = kf_int(c->kf, group, "bitrate", 0);
    gchar *out = kf_str(c->kf, group, "output-file");
    GstElement *bin = NULL, *conv, *cf, *enc = NULL, *parse, *mux, *fsink;
    GstCaps *caps;
    GstPad *pad;
    gchar *name;
    gboolean sw = TRUE;

    if (codec < 1 || codec > 3) {
        g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
                    "[%s] codec=%d (1=h264 2=h265 3=mpeg4)", group, codec);
        goto fail;
    }
    if (container != 1 && container != 2) {
        g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
                    "[%s] container=%d (1=mp4 2=mkv)", group, container);
        goto fail;
    }
    if (!out || !out[0]) {
        g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
                    "[%s] output-file is required for type=3", group);
        goto fail;
    }
    if (enc_type == 0 && ENC_HW[codec]) {
        enc = gst_element_factory_make(ENC_HW[codec], NULL);
        sw = enc == NULL; /* upstream: fall back to the SW encoder */
    }
    if (!enc)
        enc = make_el(ENC_SW[codec], NULL, err);
    name = g_strdup_printf("sink_sub_bin%u", idx);
    bin = gst_bin_new(name);
    g_free(name);
    conv = make_el("nvvideoconvert", NULL, err);
    cf = make_el("capsfilter", NULL, err);
    parse = make_el(PARSERS[codec], NULL, err);
    mux = make_el(container == 1 ? "qtmux" : "matroskamux", NULL, err);
    fsink = make_el("filesink", NULL, err);
    if (!enc || !conv || !cf || !parse || !mux || !fsink) {
        if (enc)
            gst_object_unref(enc);
        if (conv)
            gst_object_unref(conv);
        if (cf)
            gst_object_unref(cf);
        if (parse)
            gst_object_unref(parse);
        if (mux)
            gst_object_unref(mux);
        if (fsink)
            gst_object_unref(fsink);
        goto fail;
    }
    caps = gst_caps_from_string("video/x-raw, format=I420");
    g_object_set(cf, "caps", caps, NULL);
    gst_caps_unref(caps);
    if (bitrate > 0) /* x264enc/x265enc take kbit/s; HW and mpeg4 take bit/s */
        set_int_prop(enc, "bitrate", (!sw || codec == 3) ? bitrate : MAX(1, bitrate / 1000));
    if (!sw && g_key_file_has_key(c->kf, group, "iframeinterval", NULL))
        set_int_prop(enc, "iframeinterval", kf_int(c->kf, group, "iframeinterval", 0));
    else if (sw && codec != 3 && g_key_file_has_key(c->kf, group, "sw-preset", NULL))
        set_int_prop(enc, "speed-preset", kf_int(c->kf, group, "sw-preset", 1));
    g_object_set(fsink, "location", out, "sync", kf_int(c->kf, group, "sync", 0) != 0, "async",
                 FALSE, NULL);
    gst_bin_add_many(GST_BIN(bin), conv, cf, enc, parse, mux, fsink, NULL);
    if (!gst_element_link_many(conv, cf, enc, parse, mux, fsink, NULL)) {
        g_set_error(err, GST_CORE_ERROR, GST_CORE_ERROR_NEGOTIATION,
                    "[%s] encode chain link failed", group);
        goto fail;
    }
    pad = gst_element_get_static_pad(conv, "sink");
    gst_element_add_pad(bin, gst_ghost_pad_new("sink", pad));
    gst_object_unref(pad);
    g_free(out);
    return bin;

fail:
    if (bin)
        gst_object_unref(bin);
    g_free(out);
    return NULL;
}

/* copy_func receives the NvDsUserMeta and returns the new payload.
 * release_func receives the user meta, not the payload pointer. */
static gpointer copy_event_msg(gpointer data, gpointer user)
{
    NvDsUserMeta *src = (NvDsUserMeta *)data;
    NvDsEventMsgMeta *in, *out;
    (void)user;
    if (!src || !src->user_meta_data)
        return NULL;
    in = (NvDsEventMsgMeta *)src->user_meta_data;
    out = (NvDsEventMsgMeta *)g_memdup2(in, sizeof *in);
    out->objectId = g_strdup(in->objectId);
    out->sensorStr = g_strdup(in->sensorStr);
    out->ts = g_strdup(in->ts);
    return out;
}

static void release_event_msg(gpointer data, gpointer user)
{
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    NvDsEventMsgMeta *meta;
    (void)user;
    if (!um)
        return;
    meta = (NvDsEventMsgMeta *)um->user_meta_data;
    if (!meta)
        return;
    g_free(meta->objectId);
    g_free(meta->sensorStr);
    g_free(meta->ts);
    g_free(meta);
    um->user_meta_data = NULL;
}

static gboolean object_has_world(NvDsObjectMeta *obj, float feet[2])
{
    gboolean have_box = FALSE;
    if (!obj)
        return FALSE;
    feet[0] = 0.f;
    feet[1] = 0.f;
    for (NvDsMetaList *l = obj->obj_user_meta_list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (!um || !um->user_meta_data)
            continue;
        if (um->base_meta.meta_type == NVDS_OBJ_WORLD_FOOT_LOCATION)
            memcpy(feet, um->user_meta_data, sizeof(float) * 2);
        else if (um->base_meta.meta_type == NVDS_OBJ_3D_META) {
            NvDsObj3DBbox *box = (NvDsObj3DBbox *)um->user_meta_data;
            have_box = box->xLen > 0.f;
        }
    }
    return have_box;
}

/* test5 attaches NVDS_EVENT_MSG_META before nvmsgconv. This probe is the
 * same attachment, on the converter sink pad, so the sample config can stay
 * unmodified. */
static GstPadProbeReturn on_msgconv_events(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch;
    (void)user;
    if (!buf)
        return GST_PAD_PROBE_OK;
    buf = gst_buffer_make_writable(buf);
    GST_PAD_PROBE_INFO_DATA(info) = buf;
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (NvDsMetaList *fl = batch->frame_meta_list; fl; fl = fl->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)fl->data;
        gchar *sensor;
        if (!fm)
            continue;
        sensor = g_strdup_printf("Camera%u", fm->source_id + 1);
        for (NvDsMetaList *ol = fm->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
            float feet[2];
            NvDsEventMsgMeta *meta;
            NvDsUserMeta *um;
            if (!obj)
                continue;
            if (!object_has_world(obj, feet))
                continue;
            meta = (NvDsEventMsgMeta *)g_malloc0(sizeof *meta);
            meta->type = NVDS_EVENT_MOVING;
            meta->objType = NVDS_OBJECT_TYPE_PERSON;
            meta->bbox.left = obj->rect_params.left;
            meta->bbox.top = obj->rect_params.top;
            meta->bbox.width = obj->rect_params.width;
            meta->bbox.height = obj->rect_params.height;
            meta->objClassId = obj->class_id;
            meta->sensorId = (gint)fm->source_id;
            meta->frameId = fm->frame_num;
            meta->confidence = obj->confidence;
            meta->trackingId = obj->object_id;
            meta->objectId = g_strdup(obj->obj_label[0] ? obj->obj_label : "Person");
            meta->sensorStr = g_strdup(sensor);
            meta->has3DTracking = TRUE;
            meta->singleView3DTracking.ptWorldFeet[0] = feet[0];
            meta->singleView3DTracking.ptWorldFeet[1] = feet[1];
            meta->componentId = 0;
            um = nvds_acquire_user_meta_from_pool(batch);
            if (!um) {
                g_free(meta->objectId);
                g_free(meta->sensorStr);
                g_free(meta);
                continue;
            }
            um->user_meta_data = meta;
            um->base_meta.meta_type = NVDS_EVENT_MSG_META;
            um->base_meta.copy_func = copy_event_msg;
            um->base_meta.release_func = release_event_msg;
            nvds_add_user_meta_to_frame(fm, um);
        }
        g_free(sensor);
    }
    (void)pad;
    return GST_PAD_PROBE_OK;
}

static GstElement *build_msg_sink(const MsConfig *c, const char *group, GError **err)
{
    GstElement *bin, *conv, *broker;
    GstPad *pad, *ghost;
    gchar *config = NULL, *msg2p = NULL, *proto = NULL, *conn = NULL, *topic = NULL, *bcfg = NULL;

    bin = gst_bin_new("msgconv_broker_bin");
    conv = make_el("nvmsgconv", "msgconv", err);
    broker = make_el("nvmsgbroker", "msgbroker", err);
    if (!bin || !conv || !broker) {
        if (bin)
            gst_object_unref(bin);
        if (conv)
            gst_object_unref(conv);
        if (broker)
            gst_object_unref(broker);
        return NULL;
    }
    {
        gchar *raw = kf_str(c->kf, group, "msg-conv-config");
        config = raw ? resolve_path(c, raw) : NULL;
        g_free(raw);
        raw = kf_str(c->kf, group, "msg-conv-msg2p-lib");
        msg2p = raw ? resolve_path(c, raw) : NULL;
        g_free(raw);
        raw = kf_str(c->kf, group, "msg-broker-proto-lib");
        proto = raw ? resolve_path(c, raw) : NULL;
        g_free(raw);
        raw = kf_str(c->kf, group, "msg-broker-config");
        bcfg = raw ? resolve_path(c, raw) : NULL;
        g_free(raw);
    }
    conn = kf_str(c->kf, group, "msg-broker-conn-str");
    topic = kf_str(c->kf, group, "topic");
    if (config)
        g_object_set(conv, "config", config, NULL);
    if (msg2p)
        g_object_set(conv, "msg2p-lib", msg2p, NULL);
    set_int_prop(conv, "payload-type", kf_int(c->kf, group, "msg-conv-payload-type", 0));
    if (g_key_file_has_key(c->kf, group, "msg-conv-msg2p-new-api", NULL))
        g_object_set(conv, "msg2p-newapi", kf_int(c->kf, group, "msg-conv-msg2p-new-api", 0) != 0,
                     NULL);
    if (g_key_file_has_key(c->kf, group, "msg-conv-frame-interval", NULL))
        set_int_prop(conv, "frame-interval", kf_int(c->kf, group, "msg-conv-frame-interval", 1));
    if (proto)
        g_object_set(broker, "proto-lib", proto, NULL);
    if (conn)
        g_object_set(broker, "conn-str", conn, NULL);
    if (topic)
        g_object_set(broker, "topic", topic, NULL);
    if (bcfg)
        g_object_set(broker, "config", bcfg, NULL);
    /* A non-live file pipeline stalls when the broker sink stays on sync. */
    g_object_set(broker, "sync", FALSE, "async", FALSE, NULL);
    gst_bin_add_many(GST_BIN(bin), conv, broker, NULL);
    if (!gst_element_link(conv, broker)) {
        g_set_error(err, GST_CORE_ERROR, GST_CORE_ERROR_NEGOTIATION,
                    "[%s] nvmsgconv → nvmsgbroker link failed", group);
        gst_object_unref(bin);
        bin = NULL;
        goto done;
    }
    pad = gst_element_get_static_pad(conv, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, on_msgconv_events, NULL, NULL);
    ghost = gst_ghost_pad_new("sink", pad);
    gst_object_unref(pad);
    gst_element_add_pad(bin, ghost);
done:
    g_free(config);
    g_free(msg2p);
    g_free(proto);
    g_free(conn);
    g_free(topic);
    g_free(bcfg);
    return bin;
}

static GstElement *build_sink(const MsConfig *c, const MsSink *s, guint idx, GError **err)
{
    GstElement *sink = NULL;
    gboolean sync = kf_int(c->kf, s->group, "sync", 0) != 0;

    switch (s->type) {
        case SINK_FAKE:
            sink = make_el("fakesink", NULL, err);
            if (sink)
                g_object_set(sink, "sync", sync, "async", FALSE, "enable-last-sample", FALSE, NULL);
            break;
        case SINK_RENDER_EGL: {
            /* mainstream change: type=2 stays EGL when a display exists.
             * Headless acceptance has neither DISPLAY nor WAYLAND_DISPLAY. */
            const char *display = g_getenv("DISPLAY");
            const char *wayland = g_getenv("WAYLAND_DISPLAY");
            if ((!display || !display[0]) && (!wayland || !wayland[0])) {
                g_print("** INFO: sink type 2 has no DISPLAY; using fakesink\n");
                sink = make_el("fakesink", NULL, err);
                if (sink)
                    g_object_set(sink, "sync", sync, "async", FALSE, "enable-last-sample", FALSE,
                                 NULL);
                break;
            }
            sink = make_el("nveglglessink", NULL, err);
            if (sink) {
                apply_group(c, sink, s->group, RENDER_ALIASES);
                g_object_set(sink, "sync", sync, "async", FALSE, NULL);
            }
            break;
        }
        case SINK_ENCODE_FILE:
            sink = build_encode_sink(c, s->group, idx, err);
            break;
        case SINK_MSG_CONV_BROKER:
            sink = build_msg_sink(c, s->group, err);
            break;
        default:
            g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_INVALID_VALUE,
                        "[%s] type=%d is not supported (supported: 1=FakeSink, 2=EglSink, "
                        "3=File, 6=MsgConvBroker; 4=RTSP/UDP and 5=DRM are not available yet)",
                        s->group, s->type);
            return NULL;
    }
    if (sink && s->type != SINK_ENCODE_FILE &&
        g_object_class_find_property(G_OBJECT_GET_CLASS(sink), "qos") &&
        g_key_file_has_key(c->kf, s->group, "qos", NULL))
        g_object_set(sink, "qos", kf_int(c->kf, s->group, "qos", 0) != 0, NULL);
    return sink;
}

/* deepstream_app.c: fewer tiles than sources → re-layout. */
static void tiler_relayout(GstElement *tiler, guint nsrc)
{
    guint rows = 0, cols = 0;
    g_object_get(tiler, "rows", &rows, "columns", &cols, NULL);
    if (rows * cols >= nsrc)
        return;
    if (cols == 0) {
        cols = 1; /* (guint)(sqrt(n) + 0.5) */
        while ((2 * cols + 1) * (2 * cols + 1) <= 4 * nsrc)
            cols++;
    }
    rows = (nsrc + cols - 1) / cols;
    printf("** WARN: Num of Tiles less than number of sources, readjusting to %u rows, %u "
           "columns\n",
           rows, cols);
    g_object_set(tiler, "rows", rows, "columns", cols, NULL);
}

/* ------------------------------------------------------------------ */
/* probes, perf, bus, keys                                            */

/* One file per app, source, and frame. Track output includes the object ID. */
static void write_kitti_output(MsApp *app, NvDsBatchMeta *batch_meta)
{
    const char *dir = app->cfg.kitti_dir;
    if (!dir || !dir[0] || !batch_meta)
        return;
    for (NvDsMetaList *l = batch_meta->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)l->data;
        char path[1024];
        FILE *fp;
        if (!fm)
            continue;
        g_snprintf(path, sizeof path, "%s/%02u_%03u_%06lu.txt", dir, 0u, fm->pad_index,
                   (unsigned long)fm->frame_num);
        fp = fopen(path, "w");
        if (!fp)
            continue;
        for (NvDsMetaList *ol = fm->obj_meta_list; ol; ol = ol->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
            float left, top, right, bottom;
            if (!obj)
                continue;
            left = obj->rect_params.left;
            top = obj->rect_params.top;
            right = left + obj->rect_params.width;
            bottom = top + obj->rect_params.height;
            if (app->cfg.kitti_track)
                fprintf(fp, "%s %llu 0.0 0 0.0 %f %f %f %f 0.0 0.0 0.0 0.0 0.0 0.0 0.0 %f\n",
                        obj->obj_label, (unsigned long long)obj->object_id, left, top, right,
                        bottom, obj->confidence);
            else
                fprintf(fp, "%s 0.0 0 0.0 %f %f %f %f 0.0 0.0 0.0 0.0 0.0 0.0 0.0 %f\n",
                        obj->obj_label, left, top, right, bottom, obj->confidence);
        }
        fclose(fp);
    }
}

static void note_kitti_caps(GstBuffer *buf)
{
    static int noted;
    NvBufSurface *surface;
    const char *mem;
    if (noted || !buf)
        return;
    surface = gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                        g_quark_from_static_string("nvbufsurface"));
    if (!surface)
        return;
    mem = surface->memType == NVBUF_MEM_CUDA_DEVICE ? "memory:NVMM" : "memory:system";
    g_print("YOLO_TWO_VARIANT_CAPS video/x-raw(%s)\n", mem);
    noted = 1;
}

static GstPadProbeReturn on_tee_buffer(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    MsApp *app = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch;
    (void)pad;
    if (!buf)
        return GST_PAD_PROBE_OK;
    app->stats->buffers++;
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (batch)
        app->stats->batch_meta++;
    note_kitti_caps(buf);
    write_kitti_output(app, batch);
    /* mainstream change: one post-gie probe. nvinfer labels are class
     * id strings; the collector maps class_id with the processor's COCO order. */
    if (g_getenv("TRITON_YOLO_TRACE")) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(buf);
        for (NvDsMetaList *l = bm ? bm->frame_meta_list : NULL; l; l = l->next) {
            NvDsFrameMeta *fm = (NvDsFrameMeta *)l->data;
            if (!fm)
                continue;
            for (NvDsMetaList *ol = fm->obj_meta_list; ol; ol = ol->next) {
                NvDsObjectMeta *obj = (NvDsObjectMeta *)ol->data;
                if (!obj)
                    continue;
                g_print("TRITON_YOLO_DET frame=%d class_id=%d label=%s left=%.9g top=%.9g "
                        "width=%.9g height=%.9g\n",
                        fm->frame_num, obj->class_id, obj->obj_label, obj->rect_params.left,
                        obj->rect_params.top, obj->rect_params.width, obj->rect_params.height);
            }
        }
    }
    return GST_PAD_PROBE_OK;
}

/* One pipeline EOS is not four camera EOS events. The mux sends
 * GST_NVEVENT_STREAM_EOS per source. Printed only for the MV3DT collector. */
static GstPadProbeReturn on_mux_stream_eos(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstEvent *event;
    guint source_id = 0;
    (void)pad;
    (void)user;
    if (!g_getenv("MAINSTREAM_MV3DT_EOS"))
        return GST_PAD_PROBE_OK;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM))
        return GST_PAD_PROBE_OK;
    event = GST_PAD_PROBE_INFO_EVENT(info);
    if (!event || (guint)GST_EVENT_TYPE(event) != (guint)GST_NVEVENT_STREAM_EOS)
        return GST_PAD_PROBE_OK;
    /* The mux stores the pad index as source-id. gst_nvevent_parse_stream_eos
     * is declared but has no library body in this tree. */
    if (!gst_structure_get_uint(gst_event_get_structure(event), "source-id", &source_id))
        return GST_PAD_PROBE_OK;
    g_print("MV3DT_EOS source=%u\n", source_id);
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn on_mux_hardware_buffer(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    MsApp *app = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvBufSurface *surface =
        buf ? gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                        g_quark_from_static_string("nvbufsurface"))
            : NULL;
    (void)pad;
    if (surface && surface->memType == NVBUF_MEM_CUDA_DEVICE && surface->gpuId == 0 &&
        surface->surfaceList && surface->surfaceList[0].dataPtr)
        app->stats->gpu0_mux_batches++;
    else
        app->stats->host_mux_batches++;
    return GST_PAD_PROBE_OK;
}

/* The mux lives in a GStreamer module with its own HIP counter. Read that
 * loaded module before tearing down the graph, rather than a static copy. */
static guint64 plugin_counter(const char *factory_name, const char *symbol)
{
    GstElementFactory *factory = gst_element_factory_find(factory_name);
    GstPlugin *plugin = factory ? gst_plugin_feature_get_plugin(GST_PLUGIN_FEATURE(factory)) : NULL;
    const gchar *filename = plugin ? gst_plugin_get_filename(plugin) : NULL;
    void *module = filename ? dlopen(filename, RTLD_NOW | RTLD_NOLOAD) : NULL;
    guint64 (*count)(void) = module ? dlsym(module, symbol) : NULL;
    guint64 result = count ? count() : 0;
    if (module)
        dlclose(module);
    if (plugin)
        gst_object_unref(plugin);
    if (factory)
        gst_object_unref(factory);
    return result;
}

static GstPadProbeReturn on_infer_hardware_buffer(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    MsApp *app = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvBufSurface *surface =
        buf ? gst_mini_object_get_qdata(GST_MINI_OBJECT_CAST(buf),
                                        g_quark_from_static_string("nvbufsurface"))
            : NULL;
    (void)pad;
    if (surface && surface->memType == NVBUF_MEM_CUDA_DEVICE && surface->gpuId == 0 &&
        surface->surfaceList && surface->surfaceList[0].dataPtr)
        app->stats->gpu0_infer_input_batches++;
    else
        app->stats->host_infer_input_batches++;
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn on_perf_buffer(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    MsApp *app = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *bm = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    gint64 now = g_get_monotonic_time();
    (void)pad;
    if (!bm)
        return GST_PAD_PROBE_OK;
    g_mutex_lock(&app->perf_lock);
    for (NvDsMetaList *l = bm->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *fm = l->data;
        guint i = fm ? fm->pad_index : G_MAXUINT;
        if (i >= app->nsrc)
            continue;
        if (!app->perf_start[i])
            app->perf_start[i] = now;
        else
            app->perf_cnt[i]++;
    }
    g_mutex_unlock(&app->perf_lock);
    return GST_PAD_PROBE_OK;
}

/* deepstream_app_main.c perf_cb() output format */
static gboolean on_perf_timer(gpointer user)
{
    MsApp *app = user;
    gint64 now = g_get_monotonic_time();
    GString *line = g_string_new(NULL);

    g_mutex_lock(&app->perf_lock);
    if (app->perf_reports % 20 == 0) {
        g_string_append(line, "\n**PERF:  ");
        for (guint i = 0; i < app->nsrc; i++)
            g_string_append_printf(line, "FPS %u (Avg)\t", i);
        g_string_append(line, "\n");
    }
    app->perf_reports++;
    g_string_append(line, "**PERF:  ");
    for (guint i = 0; i < app->nsrc; i++) {
        gdouble fps = app->perf_cnt[i] / (gdouble)app->cfg.perf_interval_sec;
        gdouble avg = 0;
        app->perf_total[i] += app->perf_cnt[i];
        if (app->perf_start[i] && now > app->perf_start[i])
            avg = app->perf_total[i] / ((now - app->perf_start[i]) / 1e6);
        app->perf_cnt[i] = 0;
        g_string_append_printf(line, "%.2f (%.2f)\t", fps, avg);
    }
    g_mutex_unlock(&app->perf_lock);
    printf("%s\n", line->str);
    fflush(stdout);
    g_string_free(line, TRUE);
    return G_SOURCE_CONTINUE;
}

static void app_quit(MsApp *app, int rc)
{
    app->rc = rc;
    g_main_loop_quit(app->loop);
}

static gboolean on_bus(GstBus *bus, GstMessage *msg, gpointer user)
{
    MsApp *app = user;
    (void)bus;
    switch (GST_MESSAGE_TYPE(msg)) {
        case GST_MESSAGE_EOS:
            printf("** INFO: <bus_callback>: Received EOS. Exiting ...\n");
            app->stats->eos = TRUE;
            app_quit(app, 0);
            break;
        case GST_MESSAGE_ERROR: {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            g_printerr("ERROR from element %s: %s\nError details: %s\n", GST_OBJECT_NAME(msg->src),
                       e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            app_quit(app, 1);
            break;
        }
        case GST_MESSAGE_WARNING: {
            GError *e = NULL;
            gst_message_parse_warning(msg, &e, NULL);
            g_printerr("WARNING from element %s: %s\n", GST_OBJECT_NAME(msg->src),
                       e ? e->message : "?");
            g_clear_error(&e);
            break;
        }
        case GST_MESSAGE_STATE_CHANGED:
            if (GST_MESSAGE_SRC(msg) == GST_OBJECT(app->pipeline)) {
                GstState olds, news;
                gst_message_parse_state_changed(msg, &olds, &news, NULL);
                if (news == GST_STATE_PLAYING) {
                    printf("** INFO: <bus_callback>: Pipeline running\n");
                    GST_DEBUG_BIN_TO_DOT_FILE_WITH_TS(GST_BIN(app->pipeline),
                                                      GST_DEBUG_GRAPH_SHOW_ALL, "ds-app-playing");
                }
                else if (news == GST_STATE_PAUSED && olds == GST_STATE_PLAYING) {
                    printf("** INFO: <bus_callback>: Pipeline paused\n");
                }
                else if (news == GST_STATE_READY) {
                    GST_DEBUG_BIN_TO_DOT_FILE_WITH_TS(GST_BIN(app->pipeline),
                                                      GST_DEBUG_GRAPH_SHOW_ALL, "ds-app-ready");
                }
            }
            break;
        default:
            break;
    }
    return G_SOURCE_CONTINUE;
}

static void print_runtime_commands(const MsApp *app)
{
    printf("\nRuntime commands:\n"
           "\th: Print this help\n"
           "\tq: Quit\n\n"
           "\tp: Pause\n"
           "\tr: Resume\n\n");
    if (app->tiler)
        printf("NOTE: To expand a source in the 2D tiled display and view object details, "
               "left-click on the source.\n"
               "      To go back to the tiled display, right-click anywhere on the window.\n\n");
}

static gboolean on_stdin(gint fd, GIOCondition cond, gpointer user)
{
    MsApp *app = user;
    char ch;
    ssize_t n;

    if (!(cond & G_IO_IN) || (n = read(fd, &ch, 1)) <= 0) {
        app->stdin_watch = 0;
        return G_SOURCE_REMOVE; /* stdin closed: keep running */
    }
    switch (ch) {
        case 'h':
            print_runtime_commands(app);
            break;
        case 'p':
            printf("Pausing pipeline\n");
            gst_element_set_state(app->pipeline, GST_STATE_PAUSED);
            break;
        case 'r':
            printf("Resuming pipeline\n");
            gst_element_set_state(app->pipeline, GST_STATE_PLAYING);
            break;
        case 'q':
            app->quit_by_user = TRUE;
            app_quit(app, 0);
            break;
        default:
            break;
    }
    return G_SOURCE_CONTINUE;
}

static gboolean on_sigint(gpointer user)
{
    MsApp *app = user;
    printf("\n** INFO: SIGINT received, quitting\n");
    app->quit_by_user = TRUE;
    app_quit(app, 0);
    return G_SOURCE_CONTINUE;
}

/* ------------------------------------------------------------------ */

static gboolean build_pipeline(MsApp *app, GError **err)
{
    MsConfig *c = &app->cfg;
    GstElement *tail, *tee;
    guint bs = 0;
    GstPad *pad;

    app->pipeline = gst_pipeline_new("pipeline");
    app->mux = make_el("nvstreammux", "src_bin_muxer", err);
    if (!app->mux)
        return FALSE;
    gst_bin_add(GST_BIN(app->pipeline), app->mux);
    apply_group(c, app->mux, "streammux", MUX_ALIASES);
    g_object_get(app->mux, "batch-size", &bs, NULL);
    if (bs == 0 || !g_key_file_has_key(c->kf, "streammux", "batch-size", NULL))
        g_object_set(app->mux, "batch-size", MAX(1u, c->sources->len), NULL);

    if (!build_sources(app, err))
        return FALSE;
    tail = app->mux;

    if (stage_enabled(c, "primary-gie")) {
        GstElement *pgie = make_gie(c, "primary-gie", "primary_gie", err);
        if (!pgie)
            return FALSE;
        gst_bin_add(GST_BIN(app->pipeline), pgie);
        if (!gst_element_link(tail, pgie))
            goto link_fail;
        pad = gst_element_get_static_pad(pgie, "sink");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, on_infer_hardware_buffer, app, NULL);
        gst_object_unref(pad);
        tail = pgie;
    }
    if (stage_enabled(c, "tracker")) {
        GstElement *tr = make_el("nvtracker", "tracking_tracker", err);
        if (!tr)
            return FALSE;
        apply_group(c, tr, "tracker", NULL);
        gst_bin_add(GST_BIN(app->pipeline), tr);
        if (!gst_element_link(tail, tr))
            goto link_fail;
        tail = tr;
    }
    for (guint i = 0; i < c->sgies->len; i++) {
        const char *g = g_ptr_array_index(c->sgies, i);
        gchar *name = g_strdup_printf("secondary_gie_%u", i);
        GstElement *sgie = make_gie(c, g, name, err);
        g_free(name);
        if (!sgie)
            return FALSE;
        g_object_set(sgie, "process-mode", 2, NULL); /* deepstream_secondary_gie_bin.c */
        gst_bin_add(GST_BIN(app->pipeline), sgie);
        if (!gst_element_link(tail, sgie))
            goto link_fail;
        tail = sgie;
    }
    {
        const char *tgroup = "tiled-display";
        if (c->legacy && !g_key_file_has_group(c->kf, tgroup) &&
            g_key_file_has_group(c->kf, "tiler"))
            tgroup = "tiler";
        if (stage_enabled(c, tgroup)) {
            if (kf_int(c->kf, tgroup, "enable", 1) == 2)
                g_printerr("** WARN: [tiled-display] enable=2 (parallel demux) is not available; "
                           "using the tiler only\n");
            app->tiler = make_el("nvmultistreamtiler", "tiled_display_tiler", err);
            if (!app->tiler)
                return FALSE;
            apply_group(c, app->tiler, tgroup, NULL);
            tiler_relayout(app->tiler, app->nsrc);
            gst_bin_add(GST_BIN(app->pipeline), app->tiler);
            if (!gst_element_link(tail, app->tiler))
                goto link_fail;
            tail = app->tiler;
        }
    }
    if (stage_enabled(c, "osd")) {
        GstElement *osd = make_el("nvdsosd", "nvosd0", err);
        if (!osd)
            return FALSE;
        apply_group(c, osd, "osd", OSD_ALIASES);
        gst_bin_add(GST_BIN(app->pipeline), osd);
        if (!gst_element_link(tail, osd))
            goto link_fail;
        tail = osd;
    }

    tee = make_el("tee", "tiler_tee", err);
    if (!tee)
        return FALSE;
    gst_bin_add(GST_BIN(app->pipeline), tee);
    if (!gst_element_link(tail, tee))
        goto link_fail;

    if (!c->sinks->len) {
        MsSink *s = g_new0(MsSink, 1);
        s->type = SINK_FAKE;
        g_ptr_array_add(c->sinks, s);
        g_printerr("** WARN: no enabled [sinkN] group, using a fakesink\n");
    }
    for (guint i = 0; i < c->sinks->len; i++) {
        MsSink *s = g_ptr_array_index(c->sinks, i);
        GstElement *q = make_el("queue", NULL, err);
        GstElement *sink = q ? build_sink(c, s, i, err) : NULL;
        if (!q || !sink) {
            if (q)
                gst_object_unref(q);
            return FALSE;
        }
        gst_bin_add_many(GST_BIN(app->pipeline), q, sink, NULL);
        if (!gst_element_link(tee, q) || !gst_element_link(q, sink))
            goto link_fail;
        app->stats->sinks++;
    }

    pad = gst_element_get_static_pad(tee, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, on_tee_buffer, app, NULL);
    gst_object_unref(pad);

    pad = gst_element_get_static_pad(app->mux, "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, on_mux_hardware_buffer, app, NULL);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, on_mux_stream_eos, app, NULL);
    gst_object_unref(pad);

    if (c->perf_interval_sec) {
        /* deepstream_app.c: fps pad = tiler sink (or the tee without a tiler) */
        app->perf_cnt = g_new0(guint, app->nsrc);
        app->perf_total = g_new0(guint64, app->nsrc);
        app->perf_start = g_new0(gint64, app->nsrc);
        pad = gst_element_get_static_pad(app->tiler ? app->tiler : tee, "sink");
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, on_perf_buffer, app, NULL);
        gst_object_unref(pad);
    }
    app->stats->sources = app->nsrc;
    GST_DEBUG_BIN_TO_DOT_FILE_WITH_TS(GST_BIN(app->pipeline), GST_DEBUG_GRAPH_SHOW_ALL,
                                      "ds-app-null");
    return TRUE;

link_fail:
    g_set_error(err, GST_CORE_ERROR, GST_CORE_ERROR_NEGOTIATION, "failed to link the graph");
    return FALSE;
}

static void app_clear(MsApp *app)
{
    if (app->stdin_watch)
        g_source_remove(app->stdin_watch);
    if (app->perf_timer)
        g_source_remove(app->perf_timer);
    if (app->tio_saved)
        tcsetattr(STDIN_FILENO, TCSANOW, &app->tio);
    if (app->pipeline) {
        gst_element_set_state(app->pipeline, GST_STATE_NULL);
        gst_object_unref(app->pipeline);
    }
    if (app->loop)
        g_main_loop_unref(app->loop);
    g_free(app->links);
    g_free(app->perf_cnt);
    g_free(app->perf_total);
    g_free(app->perf_start);
    g_mutex_clear(&app->perf_lock);
    config_clear(&app->cfg);
}

int mainstream_app_run_opts(const MainstreamAppOptions *opts, MainstreamAppStats *stats)
{
    MsApp app;
    MainstreamAppStats local;
    GError *err = NULL;
    GstBus *bus;
    guint bus_watch, sig_watch = 0;

    memset(&app, 0, sizeof app);
    memset(&local, 0, sizeof local);
    g_mutex_init(&app.perf_lock);
    app.stats = stats ? stats : &local;
    memset(app.stats, 0, sizeof *app.stats);
    app.rc = 1;

    if (!opts || !opts->cfg_file || !opts->cfg_file[0]) {
        g_printerr("** ERROR: Specify config file with -c option\n");
        g_mutex_clear(&app.perf_lock);
        return 1;
    }
    if (!gst_is_initialized())
        gst_init(NULL, NULL);

    if (!config_load(&app.cfg, opts->cfg_file, opts->input_uri, &err) ||
        !build_pipeline(&app, &err)) {
        g_printerr("** ERROR: %s\n", err ? err->message : "config/graph error");
        g_printerr("** ERROR: Failed to create pipeline from '%s'\n", opts->cfg_file);
        g_clear_error(&err);
        app_clear(&app);
        return 1;
    }

    app.loop = g_main_loop_new(NULL, FALSE);
    bus = gst_element_get_bus(app.pipeline);
    bus_watch = gst_bus_add_watch(bus, on_bus, &app);
    gst_object_unref(bus);

    if (opts->interactive) {
        if (isatty(STDIN_FILENO) && tcgetattr(STDIN_FILENO, &app.tio) == 0) {
            struct termios t = app.tio;
            t.c_lflag &= ~(ICANON);
            tcsetattr(STDIN_FILENO, TCSANOW, &t);
            app.tio_saved = TRUE;
        }
        app.stdin_watch =
            g_unix_fd_add(STDIN_FILENO, G_IO_IN | G_IO_HUP | G_IO_ERR, on_stdin, &app);
        sig_watch = g_unix_signal_add(SIGINT, on_sigint, &app);
    }

    if (gst_element_set_state(app.pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        g_printerr("\ncan't set pipeline to playing state.\n");
        app.rc = 1;
    }
    else {
        if (opts->interactive)
            print_runtime_commands(&app);
        if (app.cfg.perf_interval_sec)
            app.perf_timer = g_timeout_add(app.cfg.perf_interval_sec * 1000, on_perf_timer, &app);
        g_main_loop_run(app.loop);
    }

    g_source_remove(bus_watch);
    if (sig_watch)
        g_source_remove(sig_watch);
    gst_element_set_state(app.pipeline, GST_STATE_NULL);
    app.stats->gpu0_hip_compositions =
        plugin_counter("nvstreammux", "gst_nv_mux_hip_compose_gpu0_count");
    app.stats->va_direct_imports =
        plugin_counter("nvvideoconvert", "gst_nv_convert_va_direct_import_count");
    app.stats->va_host_bridges =
        plugin_counter("nvvideoconvert", "gst_nv_convert_va_host_bridge_count");

    if (app.rc == 0 && !app.quit_by_user && (app.stats->buffers < 1 || app.stats->batch_meta < 1)) {
        g_printerr("** ERROR: graph finished without buffers=%u batch-meta=%u\n",
                   app.stats->buffers, app.stats->batch_meta);
        app.rc = 1;
    }
    else if (app.rc == 0) {
        printf("mainstream-app: sources=%u sinks=%u buffers=%u batch-meta=%u "
               "gpu0-mux=%u host-mux=%u gpu0-infer-in=%u host-infer-in=%u "
               "gpu0-hip-compose=%" G_GUINT64_FORMAT " "
               "va-direct-import=%" G_GUINT64_FORMAT " va-host-bridge=%" G_GUINT64_FORMAT "\n",
               app.stats->sources, app.stats->sinks, app.stats->buffers, app.stats->batch_meta,
               app.stats->gpu0_mux_batches, app.stats->host_mux_batches,
               app.stats->gpu0_infer_input_batches, app.stats->host_infer_input_batches,
               app.stats->gpu0_hip_compositions, app.stats->va_direct_imports,
               app.stats->va_host_bridges);
    }
    {
        int rc = app.rc;
        app_clear(&app);
        return rc;
    }
}

int mainstream_app_run(const char *cfg_file_path, MainstreamAppStats *stats)
{
    MainstreamAppOptions o;
    memset(&o, 0, sizeof o);
    o.cfg_file = cfg_file_path;
    return mainstream_app_run_opts(&o, stats);
}
