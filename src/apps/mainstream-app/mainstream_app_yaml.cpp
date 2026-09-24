/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * deepstream-app YAML → GKeyFile (issue #378).
 *
 * deepstream-app YAML configs (deepstream_app_config_parser_yaml.cpp) hold
 * the same groups and keys as the INI .txt configs, as a two-level
 * map: top-level group → key: scalar. So they are loaded into the same
 * GKeyFile model and interpreted by one code path. Sequences become
 * ';'-separated lists (the INI list syntax). Nested maps are skipped.
 */
#include "mainstream_app_priv.h"

#include <yaml-cpp/yaml.h>

#include <exception>
#include <string>

static std::string scalar_or_list(const YAML::Node &n)
{
    if (n.IsScalar())
        return n.as<std::string>();
    std::string s;
    if (n.IsSequence()) {
        for (const auto &it : n) {
            if (it.IsScalar()) {
                s += it.as<std::string>();
                s += ';';
            }
        }
    }
    return s;
}

extern "C" gboolean ms_app_yaml_load(const char *path, GKeyFile *kf, GError **error)
{
    YAML::Node doc;
    try {
        doc = YAML::LoadFile(path);
    }
    catch (const std::exception &e) {
        g_set_error(error, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_PARSE, "%s: %s", path, e.what());
        return FALSE;
    }
    if (!doc.IsMap()) {
        g_set_error(error, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_PARSE, "%s: not a YAML map", path);
        return FALSE;
    }
    try {
        for (const auto &g : doc) {
            if (!g.second.IsMap())
                continue;
            std::string group = g.first.as<std::string>();
            for (const auto &kv : g.second) {
                if (kv.second.IsMap() || kv.second.IsNull())
                    continue;
                std::string key = kv.first.as<std::string>();
                std::string val = scalar_or_list(kv.second);
                g_key_file_set_value(kf, group.c_str(), key.c_str(), val.c_str());
            }
        }
    }
    catch (const std::exception &e) {
        g_set_error(error, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_PARSE, "%s: %s", path, e.what());
        return FALSE;
    }
    return TRUE;
}
