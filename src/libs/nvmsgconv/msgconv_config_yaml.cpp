/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * YAML msgconv config (deepstream-test4 dstest4_msgconv_config.yml shape):
 * top-level sensorN / placeN / analyticsN maps holding the same keys as the
 * key-value groups. Each map becomes a GKeyFile group so both formats share
 * one parser (msgconv_cfg_load_keyfile).
 */
#include "msgconv_priv.h"

#include <yaml-cpp/yaml.h>

#include <string>

gboolean msgconv_cfg_load_yaml(MsgconvCfg *cfg, const gchar *file)
{
    YAML::Node root;

    try {
        root = YAML::LoadFile(file);
    }
    catch (const std::exception &e) {
        g_message("nvmsgconv: failed to load %s: %s", file, e.what());
        return FALSE;
    }
    if (!root.IsMap()) {
        g_message("nvmsgconv: %s: top level must be a map of groups", file);
        return FALSE;
    }

    GKeyFile *kf = g_key_file_new();
    for (const auto &group : root) {
        const std::string name = group.first.as<std::string>();
        if (!group.second.IsMap()) {
            g_message("nvmsgconv: %s: group %s is not a map; ignored", file, name.c_str());
            continue;
        }
        for (const auto &kv : group.second) {
            const std::string key = kv.first.as<std::string>();
            if (!kv.second.IsScalar()) {
                g_message("nvmsgconv: [%s] %s must be a scalar", name.c_str(), key.c_str());
                g_key_file_free(kf);
                return FALSE;
            }
            g_key_file_set_string(kf, name.c_str(), key.c_str(),
                                  kv.second.as<std::string>().c_str());
        }
    }
    gboolean ok = msgconv_cfg_load_keyfile(cfg, kf);
    g_key_file_free(kf);
    return ok;
}
