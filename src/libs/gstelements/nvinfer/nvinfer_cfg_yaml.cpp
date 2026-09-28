/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * DeepStream nvinfer YAML uses the same group/key/value shape as its INI
 * format. Populate a GKeyFile so both formats share validation and reload.
 */
#include <glib.h>
#include <yaml-cpp/yaml.h>

#include <exception>
#include <string>

extern "C" gboolean nvinfer_cfg_load_yaml(const gchar *path, GKeyFile *kf, GError **err)
{
    try {
        YAML::Node doc = YAML::LoadFile(path);
        if (!doc.IsMap()) {
            g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_PARSE,
                        "%s: expected a YAML group map", path);
            return FALSE;
        }
        for (const auto &group : doc) {
            std::string name = group.first.as<std::string>();
            if (name != "property" && name.compare(0, 12, "class-attrs-") != 0)
                continue;
            if (group.second.IsNull())
                continue;
            if (!group.second.IsMap()) {
                g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_PARSE,
                            "%s: %s must be a key/value map", path, name.c_str());
                return FALSE;
            }
            for (const auto &entry : group.second) {
                std::string key = entry.first.as<std::string>();
                std::string value;
                if (entry.second.IsScalar()) {
                    value = entry.second.as<std::string>();
                }
                else if (entry.second.IsSequence()) {
                    for (const auto &item : entry.second) {
                        if (!item.IsScalar()) {
                            g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_PARSE,
                                        "%s: %s/%s must contain scalars", path, name.c_str(),
                                        key.c_str());
                            return FALSE;
                        }
                        if (!value.empty())
                            value += ';';
                        value += item.as<std::string>();
                    }
                }
                else {
                    g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_PARSE,
                                "%s: %s/%s must be a scalar or list", path, name.c_str(),
                                key.c_str());
                    return FALSE;
                }
                g_key_file_set_value(kf, name.c_str(), key.c_str(), value.c_str());
            }
        }
        return TRUE;
    }
    catch (const std::exception &e) {
        g_set_error(err, G_KEY_FILE_ERROR, G_KEY_FILE_ERROR_PARSE, "%s: %s", path, e.what());
        return FALSE;
    }
}
