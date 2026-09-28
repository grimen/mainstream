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
#include <cmath>
#include <limits>
#include <sstream>
#include <utility>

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
    "segmentation-threshold",
    "segmentation-output-order",
    "classifier-type",
    "is-classifier",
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
    else if (strcmp(key, "process-mode") == 0)
        cfg->process_mode = atoi(val);
    else if (strcmp(key, "gie-unique-id") == 0 || strcmp(key, "unique-id") == 0)
        cfg->unique_id = (guint)atoi(val);
    else if (strcmp(key, "network-type") == 0)
        cfg->network_type = atoi(val);
    else if (strcmp(key, "num-detected-classes") == 0)
        cfg->num_classes = atoi(val);
    else if (strcmp(key, "cluster-mode") == 0)
        cfg->cluster_mode = atoi(val);
    else if (strcmp(key, "output-blob-names") == 0) {
        cfg->output_blobs.clear();
        std::stringstream input(val);
        std::string name;
        while (std::getline(input, name, ';')) {
            name = trim(name);
            if (!name.empty())
                cfg->output_blobs.push_back(name);
        }
        cfg->output_blob = cfg->output_blobs.empty() ? "" : cfg->output_blobs.front();
    }
    else if (strcmp(key, "pre-cluster-threshold") == 0)
        cfg->pre_cluster_threshold = (float)g_ascii_strtod(val, NULL);
    else if (strcmp(key, "nms-iou-threshold") == 0)
        cfg->nms_iou_threshold = (float)g_ascii_strtod(val, NULL);
    else if (strcmp(key, "topk") == 0)
        cfg->topk = atoi(val);
    else if (strcmp(key, "eps") == 0)
        cfg->eps = (float)g_ascii_strtod(val, NULL);
    else if (strcmp(key, "minBoxes") == 0)
        cfg->min_boxes = atoi(val);
    else if (strcmp(key, "dbscan-min-score") == 0)
        cfg->dbscan_min_score = (float)g_ascii_strtod(val, NULL);
    else if (strcmp(key, "classifier-threshold") == 0)
        cfg->classifier_threshold = (float)g_ascii_strtod(val, NULL);
    else if (strcmp(key, "segmentation-threshold") == 0) {
        std::string input = trim(val);
        char *end = NULL;
        cfg->segmentation_threshold = (float)g_ascii_strtod(input.c_str(), &end);
        if (end == input.c_str() || *end != '\0')
            cfg->segmentation_threshold = std::numeric_limits<float>::quiet_NaN();
    }
    else if (strcmp(key, "segmentation-output-order") == 0) {
        std::string input = trim(val);
        char *end = NULL;
        long order = strtol(input.c_str(), &end, 10);
        cfg->segmentation_output_order =
            end != input.c_str() && *end == '\0' && order >= 0 && order <= 1 ? (int)order : -1;
    }
    else if (strcmp(key, "classifier-type") == 0)
        cfg->classifier_type = val;
    else if (strcmp(key, "operate-on-class-ids") == 0) {
        cfg->operate_on_class_ids.clear();
        std::stringstream input(val);
        std::string item;
        while (std::getline(input, item, ';'))
            if (!trim(item).empty())
                cfg->operate_on_class_ids.push_back(atoi(item.c_str()));
    }
}

static void apply_scoped_key(NvDsPostprocessCfg *cfg, const std::string &section,
                             const std::string &key, const std::string &val)
{
    if (section == "class-attrs-all" || section.rfind("class-attrs-", 0) == 0) {
        NvDsPostprocessClassCfg *attrs = NULL;
        if (section != "class-attrs-all") {
            const char *id = section.c_str() + strlen("class-attrs-");
            char *end = NULL;
            long n = strtol(id, &end, 10);
            if (id[0] && end && *end == '\0' && n >= 0 && n <= G_MAXINT)
                attrs = &cfg->class_attrs[(int)n];
        }
        if (key == "pre-cluster-threshold") {
            float v = (float)g_ascii_strtod(val.c_str(), NULL);
            if (attrs) {
                attrs->has_threshold = true;
                attrs->threshold = v;
            }
            else if (section == "class-attrs-all")
                cfg->pre_cluster_threshold = v;
        }
        else if (key == "nms-iou-threshold") {
            float v = (float)g_ascii_strtod(val.c_str(), NULL);
            if (attrs) {
                attrs->has_nms_iou = true;
                attrs->nms_iou = v;
            }
            else if (section == "class-attrs-all")
                cfg->nms_iou_threshold = v;
        }
        else if (key == "topk") {
            int v = atoi(val.c_str());
            if (attrs) {
                attrs->has_topk = true;
                attrs->topk = v;
            }
            else if (section == "class-attrs-all")
                cfg->topk = v;
        }
        else if (key == "eps") {
            float v = (float)g_ascii_strtod(val.c_str(), NULL);
            if (attrs) {
                attrs->has_eps = true;
                attrs->eps = v;
            }
            else if (section == "class-attrs-all")
                cfg->eps = v;
        }
        else if (key == "minBoxes") {
            int v = atoi(val.c_str());
            if (attrs) {
                attrs->has_min_boxes = true;
                attrs->min_boxes = v;
            }
            else if (section == "class-attrs-all")
                cfg->min_boxes = v;
        }
        else if (key == "dbscan-min-score") {
            float v = (float)g_ascii_strtod(val.c_str(), NULL);
            if (attrs) {
                attrs->has_dbscan_score = true;
                attrs->dbscan_score = v;
            }
            else if (section == "class-attrs-all")
                cfg->dbscan_min_score = v;
        }
        else
            apply_key(cfg, key.c_str(), val.c_str());
    }
    else
        apply_key(cfg, key.c_str(), val.c_str());
}

static void load_labels(NvDsPostprocessCfg *cfg, const std::string &path,
                        const std::string &config_path)
{
    std::string resolved = path;
    if (!path.empty() && path[0] != '/') {
        size_t slash = config_path.find_last_of('/');
        resolved = (slash == std::string::npos ? "" : config_path.substr(0, slash + 1)) + path;
    }
    std::ifstream in(resolved);
    if (!in)
        return;
    cfg->labels.clear();
    cfg->label_rows.clear();
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty())
            continue;
        std::stringstream input(line);
        std::string label;
        std::vector<std::string> row;
        while (std::getline(input, label, ';'))
            row.push_back(trim(label));
        if (!row.empty()) {
            cfg->labels.push_back(row.front());
            cfg->label_rows.push_back(std::move(row));
        }
    }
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
            if (strcmp(keys[k], "labelfile-path") == 0)
                load_labels(cfg, val ? val : "", path);
            apply_scoped_key(cfg, secs[s], keys[k], val ? val : "");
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
    std::string section;
    while (std::getline(in, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == '%')
            continue;
        if (t.back() == ':') {
            section = trim(t.substr(0, t.size() - 1));
            continue;
        }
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
        if (key == "labelfile-path")
            load_labels(cfg, val, path);
        apply_scoped_key(cfg, section, key, val);
    }
    return TRUE;
}

gboolean nvdspostprocess_cfg_parse(NvDsPostprocessCfg *cfg, const char *path)
{
    if (!cfg || !path || !path[0])
        return FALSE;
    NvDsPostprocessCfg parsed;
    size_t n = strlen(path);
    gboolean ok;
    if ((n > 4 && strcmp(path + n - 4, ".yml") == 0) ||
        (n > 5 && strcmp(path + n - 5, ".yaml") == 0))
        ok = parse_yaml(&parsed, path);
    else
        ok = parse_ini(&parsed, path);
    if (!ok)
        return FALSE;
    if ((parsed.segmentation_output_order != 0 && parsed.segmentation_output_order != 1) ||
        !std::isfinite(parsed.segmentation_threshold) ||
        parsed.segmentation_threshold < 0.f || parsed.segmentation_threshold > 1.f) {
        g_warning("nvdspostprocess: invalid segmentation order or threshold in %s", path);
        return FALSE;
    }
    *cfg = std::move(parsed);
    return TRUE;
}
