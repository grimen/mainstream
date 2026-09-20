/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Clean-room NvDsYamlParser: YAML groups → GObject properties on the
 * element. Keys that are not GObject properties are skipped (no invented
 * nvinfer keys). Frozen includes/nvds_yml_parser.h.
 */
#include "nvds_yml_parser.h"

#include <yaml-cpp/yaml.h>

#include <cstring>
#include <string>

static std::string dirname_of(const char *path)
{
    if (!path || !path[0])
        return ".";
    const char *slash = strrchr(path, '/');
    if (!slash)
        return ".";
    return std::string(path, slash);
}

static std::string resolve_path(const char *cfg, const std::string &val)
{
    if (val.empty() || val[0] == '/')
        return val;
    return dirname_of(cfg) + "/" + val;
}

static YAML::Node load_group(gchar *cfg, const char *group, NvDsYamlParserStatus *st)
{
    *st = NVDS_YAML_PARSER_ERROR;
    if (!cfg || !group)
        return YAML::Node();
    YAML::Node doc;
    try {
        doc = YAML::LoadFile(cfg);
    } catch (...) {
        return YAML::Node();
    }
    if (!doc || !doc[group] || !doc[group].IsMap())
        return YAML::Node();
    YAML::Node g = doc[group];
    if (g["enable"]) {
        int on = 1;
        try {
            on = g["enable"].as<int>();
        } catch (...) {
            try {
                on = g["enable"].as<bool>() ? 1 : 0;
            } catch (...) {
            }
        }
        if (on == 0) {
            *st = NVDS_YAML_PARSER_DISABLED;
            return YAML::Node();
        }
    }
    *st = NVDS_YAML_PARSER_SUCCESS;
    return g;
}

static const char *alias_key(const std::string &k)
{
    if (k == "config-file")
        return "config-file-path";
    return k.c_str();
}

static gboolean is_path_key(const char *k)
{
    return strcmp(k, "location") == 0 || strcmp(k, "config-file-path") == 0 ||
           strcmp(k, "ll-config-file") == 0 || strcmp(k, "ll-lib-file") == 0 ||
           strcmp(k, "model-engine-file") == 0;
}

static NvDsYamlParserStatus apply_map(GstElement *element, gchar *cfg, const YAML::Node &g)
{
    if (!element)
        return NVDS_YAML_PARSER_ERROR;
    GObjectClass *klass = G_OBJECT_GET_CLASS(element);
    for (auto it = g.begin(); it != g.end(); ++it) {
        std::string raw = it->first.as<std::string>();
        if (raw == "enable" || raw == "plugin-type")
            continue;
        const char *key = alias_key(raw);
        GParamSpec *ps = g_object_class_find_property(klass, key);
        if (!ps)
            continue;
        GType t = G_PARAM_SPEC_VALUE_TYPE(ps);
        try {
            if (t == G_TYPE_STRING) {
                std::string s = it->second.as<std::string>();
                if (is_path_key(key))
                    s = resolve_path(cfg, s);
                g_object_set(element, key, s.c_str(), NULL);
            } else if (t == G_TYPE_BOOLEAN) {
                g_object_set(element, key, (gboolean)it->second.as<bool>(), NULL);
            } else if (t == G_TYPE_UINT) {
                g_object_set(element, key, (guint)it->second.as<unsigned>(), NULL);
            } else if (t == G_TYPE_INT) {
                g_object_set(element, key, (gint)it->second.as<int>(), NULL);
            } else if (t == G_TYPE_FLOAT) {
                g_object_set(element, key, it->second.as<float>(), NULL);
            } else if (t == G_TYPE_DOUBLE) {
                g_object_set(element, key, it->second.as<double>(), NULL);
            } else if (t == G_TYPE_UINT64) {
                g_object_set(element, key, (guint64)it->second.as<uint64_t>(), NULL);
            } else if (G_TYPE_IS_ENUM(t)) {
                g_object_set(element, key, it->second.as<int>(), NULL);
            }
        } catch (...) {
            return NVDS_YAML_PARSER_ERROR;
        }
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
    if (!list || !list.IsSequence())
        return NVDS_YAML_PARSER_SUCCESS;
    for (auto it : list)
        *src_list = g_list_append(*src_list, g_strdup(it.as<std::string>().c_str()));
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
        int v = g["plugin-type"].as<int>();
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
    memset(codec_status, 0, sizeof *codec_status);
    codec_status->enable = TRUE;
    codec_status->codec_type = 1;
    NvDsYamlParserStatus st;
    YAML::Node g = load_group(cfg_file_path, group, &st);
    if (st != NVDS_YAML_PARSER_SUCCESS)
        return st;
    if (g["codec"])
        codec_status->codec_type = g["codec"].as<guint>();
    if (g["enc-type"])
        codec_status->codec_type = g["enc-type"].as<guint>() == 0 ? 1 : g["enc-type"].as<guint>();
    codec_status->enable = TRUE;
    return NVDS_YAML_PARSER_SUCCESS;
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
    if (g["position"])
        *position = g["position"].as<guint>();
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
    YAML::Node g = load_group(cfg_file_path, group, &st);
    if (st == NVDS_YAML_PARSER_DISABLED)
        return FALSE;
    if (st != NVDS_YAML_PARSER_SUCCESS)
        return FALSE;
    return TRUE;
}

} /* extern C */
