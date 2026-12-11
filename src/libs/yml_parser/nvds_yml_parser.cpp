/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Clean-room NvDsYamlParser: YAML groups → GObject properties on the
 * element. Keys that are not GObject properties are skipped (no invented
 * nvinfer keys). Scalars are converted by the property's GType: booleans
 * accept 0/1 as in the sample-app YAMLs, everything else goes through
 * gst_value_deserialize (numbers, enum name/nick, flags, GstCaps).
 * Frozen includes/nvds_yml_parser.h.
 */
#include "nvds_yml_parser.h"

#include <yaml-cpp/yaml.h>

#include <cstring>
#include <string>

/* path is the config file find_group() just loaded: never NULL or empty. */
static std::string dirname_of(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (!slash)
        return ".";
    return std::string(path, slash);
}

/* scheme://… only. A bare "scheme:" prefix is also what a relative file name
 * with a colon in it looks like (model:v2.onnx), and that stays a path. */
static bool is_uri(const std::string &val)
{
    if (!gst_uri_is_valid(val.c_str()))
        return false;
    return val.compare(val.find(':'), 3, "://") == 0;
}

static std::string resolve_path(const char *cfg, const std::string &val)
{
    if (val.empty() || val[0] == '/' || is_uri(val))
        return val;
    return dirname_of(cfg) + "/" + val;
}

/* 0/1 (the form the sample YAMLs use), and the YAML/GStreamer words. */
static bool parse_bool(const std::string &in, gboolean *out)
{
    gchar *low = g_ascii_strdown(in.c_str(), -1);
    std::string s = g_strstrip(low);
    g_free(low);
    if (s == "true" || s == "yes" || s == "on" || s == "y" || s == "t") {
        *out = TRUE;
        return true;
    }
    if (s == "false" || s == "no" || s == "off" || s == "n" || s == "f") {
        *out = FALSE;
        return true;
    }
    if (s.empty())
        return false;
    char *end = NULL;
    long long v = g_ascii_strtoll(s.c_str(), &end, 10);
    if (!end || *end != '\0')
        return false;
    *out = v != 0 ? TRUE : FALSE;
    return true;
}

/* Group lookup without the enable check; not a map when absent. A group that
 * is present but empty (every key commented out) is a YAML null: DeepStream
 * iterates it, finds no keys and keeps its defaults, so it is an empty map. */
static YAML::Node find_group(gchar *cfg, const char *group)
{
    if (!cfg || !group)
        return YAML::Node();
    YAML::Node doc;
    try {
        doc = YAML::LoadFile(cfg);
    }
    catch (...) {
        return YAML::Node();
    }
    if (!doc || !doc.IsMap() || !doc[group])
        return YAML::Node();
    if (doc[group].IsNull())
        return YAML::Node(YAML::NodeType::Map);
    if (!doc[group].IsMap())
        return YAML::Node();
    return doc[group];
}

/* `enable` key of a group; absent means enabled. DeepStream reads it with
 * as<gboolean>() (deepstream_gie_yaml.cpp), which throws on a value that is
 * not a boolean: that is ERROR here, not a silently enabled group. */
static NvDsYamlParserStatus group_enabled(const YAML::Node &g)
{
    if (!g["enable"])
        return NVDS_YAML_PARSER_SUCCESS;
    gboolean on = TRUE;
    if (!g["enable"].IsScalar() || !parse_bool(g["enable"].Scalar(), &on))
        return NVDS_YAML_PARSER_ERROR;
    return on ? NVDS_YAML_PARSER_SUCCESS : NVDS_YAML_PARSER_DISABLED;
}

static YAML::Node load_group(gchar *cfg, const char *group, NvDsYamlParserStatus *st)
{
    *st = NVDS_YAML_PARSER_ERROR;
    YAML::Node g = find_group(cfg, group);
    if (!g.IsMap())
        return YAML::Node();
    *st = group_enabled(g);
    if (*st != NVDS_YAML_PARSER_SUCCESS)
        return YAML::Node();
    return g;
}

/* The key names the property; `config-file` falls back to nvinfer's
 * `config-file-path` only when the element has no `config-file`
 * (nvdsanalytics / nvdspreprocess / nvdewarper do). */
static GParamSpec *find_prop(GObjectClass *klass, const std::string &key)
{
    GParamSpec *ps = g_object_class_find_property(klass, key.c_str());
    if (!ps && key == "config-file")
        ps = g_object_class_find_property(klass, "config-file-path");
    return ps;
}

static gboolean is_path_key(const char *k)
{
    return strcmp(k, "location") == 0 || strcmp(k, "config-file-path") == 0 ||
           strcmp(k, "config-file") == 0 || strcmp(k, "ll-config-file") == 0 ||
           strcmp(k, "ll-lib-file") == 0 || strcmp(k, "model-engine-file") == 0;
}

/* Types with no string form (objects, pointers, ...) are not settable
 * from YAML and are skipped like unknown keys. */
static gboolean settable_from_string(GType t)
{
    GType f = G_TYPE_FUNDAMENTAL(t);
    return f != G_TYPE_OBJECT && f != G_TYPE_INTERFACE && f != G_TYPE_POINTER &&
           f != G_TYPE_PARAM && f != G_TYPE_VARIANT;
}

static NvDsYamlParserStatus set_prop(GstElement *element, gchar *cfg, GParamSpec *ps,
                                     const std::string &val)
{
    const char *name = g_param_spec_get_name(ps);
    GType t = G_PARAM_SPEC_VALUE_TYPE(ps);
    GValue v = G_VALUE_INIT;
    g_value_init(&v, t);
    if (t == G_TYPE_STRING) {
        g_value_set_string(&v, is_path_key(name) ? resolve_path(cfg, val).c_str() : val.c_str());
    }
    else if (t == G_TYPE_BOOLEAN) {
        gboolean b = FALSE;
        if (!parse_bool(val, &b)) {
            g_value_unset(&v);
            return NVDS_YAML_PARSER_ERROR;
        }
        g_value_set_boolean(&v, b);
    }
    else if (!gst_value_deserialize(&v, val.c_str())) {
        /* numbers, enums (name/nick/value), flags, GstCaps, ... */
        g_value_unset(&v);
        return NVDS_YAML_PARSER_ERROR;
    }
    /* Out-of-range values are errors, not silently clamped. */
    if (g_param_value_validate(ps, &v)) {
        g_value_unset(&v);
        return NVDS_YAML_PARSER_ERROR;
    }
    g_object_set_property(G_OBJECT(element), name, &v);
    g_value_unset(&v);
    return NVDS_YAML_PARSER_SUCCESS;
}

static NvDsYamlParserStatus apply_map(GstElement *element, gchar *cfg, const YAML::Node &g)
{
    if (!element)
        return NVDS_YAML_PARSER_ERROR;
    GObjectClass *klass = G_OBJECT_GET_CLASS(element);
    for (auto it = g.begin(); it != g.end(); ++it) {
        if (!it->first.IsScalar())
            continue;
        const std::string &raw = it->first.Scalar();
        if (raw == "enable" || raw == "plugin-type")
            continue;
        GParamSpec *ps = find_prop(klass, raw);
        if (!ps || !(ps->flags & G_PARAM_WRITABLE) || (ps->flags & G_PARAM_CONSTRUCT_ONLY) ||
            !settable_from_string(G_PARAM_SPEC_VALUE_TYPE(ps)))
            continue;
        if (!it->second.IsScalar())
            continue;
        if (set_prop(element, cfg, ps, it->second.Scalar()) != NVDS_YAML_PARSER_SUCCESS)
            return NVDS_YAML_PARSER_ERROR;
    }
    return NVDS_YAML_PARSER_SUCCESS;
}

static NvDsYamlParserStatus parse_element(GstElement *element, gchar *cfg, const char *group)
{
    NvDsYamlParserStatus st;
    YAML::Node g = load_group(cfg, group, &st);
    if (st != NVDS_YAML_PARSER_SUCCESS)
        return st;
    return apply_map(element, cfg, g);
}

extern "C" {

NvDsYamlParserStatus nvds_parse_file_source(GstElement *element, gchar *cfg_file_path,
                                            const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_uridecodebin(GstElement *element, gchar *cfg_file_path,
                                             const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_rtsp_source(GstElement *element, gchar *cfg_file_path,
                                            const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_nvarguscamerasrc(GstElement *element, gchar *cfg_file_path,
                                                 const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_v4l2src(GstElement *element, gchar *cfg_file_path,
                                        const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_multifilesrc(GstElement *element, gchar *cfg_file_path,
                                             const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_alsasrc(GstElement *element, gchar *cfg_file_path,
                                        const char *group)
{
    return parse_element(element, cfg_file_path, group);
}

NvDsYamlParserStatus nvds_parse_source_list(GList **src_list, gchar *cfg_file_path,
                                            const char *group)
{
    if (!src_list)
        return NVDS_YAML_PARSER_ERROR;
    *src_list = NULL;
    NvDsYamlParserStatus st;
    YAML::Node g = load_group(cfg_file_path, group, &st);
    if (st != NVDS_YAML_PARSER_SUCCESS)
        return st;
    YAML::Node list = g["list"] ? g["list"] : (g["uri-list"] ? g["uri-list"] : YAML::Node());
    if (!list || list.IsNull())
        return NVDS_YAML_PARSER_SUCCESS;
    /* Header: "list" holds semicolon separated uri(s); a trailing ';'
     * (dstest3_config.yml) adds no entry. DeepStream reads string keys with
     * as<std::string>(), which throws on a sequence or a mapping: ERROR. */
    if (!list.IsScalar())
        return NVDS_YAML_PARSER_ERROR;
    gchar **parts = g_strsplit(list.Scalar().c_str(), ";", -1);
    for (gchar **p = parts; *p; ++p) {
        gchar *u = g_strstrip(g_strdup(*p));
        if (!u[0]) {
            g_free(u);
            continue;
        }
        *src_list = g_list_append(*src_list, u);
    }
    g_strfreev(parts);
    return NVDS_YAML_PARSER_SUCCESS;
}

NvDsYamlParserStatus nvds_parse_streammux(GstElement *element, gchar *cfg_file_path,
                                          const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_tracker(GstElement *element, gchar *cfg_file_path,
                                        const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_osd(GstElement *element, gchar *cfg_file_path, const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_tiler(GstElement *element, gchar *cfg_file_path, const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_msgbroker(GstElement *element, gchar *cfg_file_path,
                                          const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_msgconv(GstElement *element, gchar *cfg_file_path,
                                        const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_gie(GstElement *element, gchar *cfg_file_path, const char *group)
{
    return parse_element(element, cfg_file_path, group);
}

NvDsYamlParserStatus nvds_parse_gie_type(NvDsGieType *gie_type, gchar *cfg_file_path,
                                         const char *group)
{
    if (!gie_type)
        return NVDS_YAML_PARSER_ERROR;
    *gie_type = NVDS_GIE_PLUGIN_INFER;
    NvDsYamlParserStatus st;
    YAML::Node g = load_group(cfg_file_path, group, &st);
    if (st != NVDS_YAML_PARSER_SUCCESS)
        return st;
    if (g["plugin-type"]) {
        int v = 0;
        try {
            v = g["plugin-type"].as<int>();
        }
        catch (...) {
            return NVDS_YAML_PARSER_ERROR;
        }
        *gie_type = (v == 1) ? NVDS_GIE_PLUGIN_INFER_SERVER : NVDS_GIE_PLUGIN_INFER;
    }
    return NVDS_YAML_PARSER_SUCCESS;
}

NvDsYamlParserStatus nvds_parse_egl_sink(GstElement *element, gchar *cfg_file_path,
                                         const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_3d_sink(GstElement *element, gchar *cfg_file_path,
                                        const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_file_sink(GstElement *element, gchar *cfg_file_path,
                                          const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_fake_sink(GstElement *element, gchar *cfg_file_path,
                                          const char *group)
{
    return parse_element(element, cfg_file_path, group);
}

NvDsYamlParserStatus nvds_parse_codec_status(gchar *cfg_file_path, const char *group,
                                             NvDsYamlCodecStatus *codec_status)
{
    if (!codec_status)
        return NVDS_YAML_PARSER_ERROR;
    /* No encoder group: nothing enabled. codec 1 = h264 (header). */
    codec_status->enable = FALSE;
    codec_status->codec_type = 1;
    YAML::Node g = find_group(cfg_file_path, group);
    if (!g.IsMap())
        return NVDS_YAML_PARSER_ERROR;
    /* The codec is reported even when the group is disabled. `enc-type`
     * (hw/sw in deepstream-app) is not the codec and is ignored here. */
    if (g["codec"]) {
        guint64 c = 0;
        if (!g["codec"].IsScalar() ||
            !g_ascii_string_to_unsigned(g["codec"].Scalar().c_str(), 10, 1, G_MAXUINT, &c, NULL))
            return NVDS_YAML_PARSER_ERROR;
        codec_status->codec_type = (guint)c;
    }
    NvDsYamlParserStatus st = group_enabled(g);
    codec_status->enable = st == NVDS_YAML_PARSER_SUCCESS;
    return st;
}

NvDsYamlParserStatus nvds_parse_nvv4l2h264enc(GstElement *element, gchar *cfg_file_path,
                                              const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_nvv4l2h265enc(GstElement *element, gchar *cfg_file_path,
                                              const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_multiurisrcbin(GstElement *element, gchar *cfg_file_path,
                                               const char *group)
{
    return parse_element(element, cfg_file_path, group);
}
NvDsYamlParserStatus nvds_parse_nvxfer(GstElement *element, gchar *cfg_file_path, const char *group)
{
    return parse_element(element, cfg_file_path, group);
}

NvDsYamlParserStatus nvds_parse_nvxfer_position(gchar *cfg_file_path, const char *group,
                                                guint *position)
{
    if (!position)
        return NVDS_YAML_PARSER_ERROR;
    *position = 0;
    NvDsYamlParserStatus st;
    YAML::Node g = load_group(cfg_file_path, group, &st);
    if (st != NVDS_YAML_PARSER_SUCCESS)
        return st;
    if (g["position"]) {
        try {
            *position = g["position"].as<guint>();
        }
        catch (...) {
            return NVDS_YAML_PARSER_ERROR;
        }
    }
    return NVDS_YAML_PARSER_SUCCESS;
}

NvDsYamlParserStatus nvds_parse_nvdsanalytics(GstElement *element, gchar *cfg_file_path,
                                              const char *group)
{
    return parse_element(element, cfg_file_path, group);
}

gboolean check_enable_status(gchar *cfg_file_path, const char *group)
{
    NvDsYamlParserStatus st;
    load_group(cfg_file_path, group, &st);
    return st == NVDS_YAML_PARSER_SUCCESS;
}

} /* extern C */
