/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdspostprocess INI/YAML subset. Keys from DS config_detector.yml.
 * Unknown keys: warn + continue.
 */
#include "postprocess_cfg.h"

#include <stdio.h>
#include <string.h>

#include <fstream>

static const char *k_keys[] = {
    "gpu-id",
    "process-mode",
    "num-detected-classes",
    "gie-unique-id",
    "unique-id",
    "cluster-mode",
    "output-blob-names",
    "network-type",
    "labelfile-path",
    "network-mode",
    "custom-lib-path",
    "operate-on-class-ids",
    "classifier-threshold",
    "classifier-type",
    "pre-cluster-threshold",
    "nms-iou-threshold",
    "topk",
    "eps",
    "minBoxes",
    "detected-min-w",
    "detected-min-h",
    "dbscan-min-score",
};

static int key_known(const char *k)
{
    if (!k)
        return 0;
    if (g_str_has_prefix(k, "class-attrs-"))
        return 1;
    for (size_t i = 0; i < G_N_ELEMENTS(k_keys); i++) {
        if (strcmp(k, k_keys[i]) == 0)
            return 1;
    }
    return 0;
}

static std::string trim(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r'))
        a++;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r'))
        b--;
    return s.substr(a, b - a);
}

void nvdspostprocess_cfg_init(NvDsPostprocessCfg *cfg)
{
    *cfg = NvDsPostprocessCfg();
}

static void apply_key(NvDsPostprocessCfg *cfg, const char *key, const char *val)
{
    if (!key_known(key)) {
        g_warning("nvdspostprocess: unknown config key '%s' (warn+continue)", key);
        return;
    }
    if (!val)
        return;
    if (strcmp(key, "gpu-id") == 0)
        cfg->gpu_id = (guint)atoi(val);
    else if (strcmp(key, "gie-unique-id") == 0 || strcmp(key, "unique-id") == 0)
        cfg->unique_id = (guint)atoi(val);
    else if (strcmp(key, "network-type") == 0)
        cfg->network_type = atoi(val);
    else if (strcmp(key, "num-detected-classes") == 0)
        cfg->num_classes = atoi(val);
    else if (strcmp(key, "cluster-mode") == 0)
        cfg->cluster_mode = atoi(val);
    else if (strcmp(key, "output-blob-names") == 0) {
        cfg->output_blob = val;
        size_t sc = cfg->output_blob.find(';');
        if (sc != std::string::npos)
            cfg->output_blob = cfg->output_blob.substr(0, sc);
    }
    else if (strcmp(key, "pre-cluster-threshold") == 0)
        cfg->pre_cluster_threshold = (float)g_ascii_strtod(val, NULL);
}

static gboolean parse_ini(NvDsPostprocessCfg *cfg, const char *path)
{
    GKeyFile *kf = g_key_file_new();
    GError *err = NULL;
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &err)) {
        g_warning("nvdspostprocess: config load failed: %s", err ? err->message : "?");
        g_clear_error(&err);
        g_key_file_free(kf);
        return FALSE;
    }
    gsize nsec = 0;
    gchar **secs = g_key_file_get_groups(kf, &nsec);
    for (gsize s = 0; s < nsec; s++) {
        gsize nkeys = 0;
        gchar **keys = g_key_file_get_keys(kf, secs[s], &nkeys, NULL);
        for (gsize k = 0; k < nkeys; k++) {
            gchar *val = g_key_file_get_value(kf, secs[s], keys[k], NULL);
            apply_key(cfg, keys[k], val ? val : "");
            g_free(val);
        }
        g_strfreev(keys);
    }
    g_strfreev(secs);
    g_key_file_free(kf);
    return TRUE;
}

static gboolean parse_yaml(NvDsPostprocessCfg *cfg, const char *path)
{
    std::ifstream in(path);
    if (!in) {
        g_warning("nvdspostprocess: cannot open %s", path);
        return FALSE;
    }
    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == '%')
            continue;
        if (t.back() == ':')
            continue;
        size_t colon = t.find(':');
        if (colon == std::string::npos)
            continue;
        std::string key = trim(t.substr(0, colon));
        std::string val = trim(t.substr(colon + 1));
        if (!val.empty() && val[0] == '"') {
            if (val.size() >= 2 && val.back() == '"')
                val = val.substr(1, val.size() - 2);
        }
        size_t hash = val.find(" #");
        if (hash != std::string::npos)
            val = trim(val.substr(0, hash));
        apply_key(cfg, key.c_str(), val.c_str());
    }
    return TRUE;
}

gboolean nvdspostprocess_cfg_parse(NvDsPostprocessCfg *cfg, const char *path)
{
    if (!cfg || !path || !path[0])
        return FALSE;
    nvdspostprocess_cfg_init(cfg);
    size_t n = strlen(path);
    if ((n > 4 && strcmp(path + n - 4, ".yml") == 0) ||
        (n > 5 && strcmp(path + n - 5, ".yaml") == 0))
        return parse_yaml(cfg, path);
    return parse_ini(cfg, path);
}
