/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdspreprocess INI/YAML subset. Keys from DS gst-nvdspreprocess
 * nvdspreprocess_property_parser.h. Unknown keys: warn + continue.
 */
#include "preprocess_cfg.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <fstream>

static const char *k_keys[] = {
    "enable",
    "target-unique-ids",
    "operate-on-gie-id",
    "unique-id",
    "gpu-id",
    "process-on-frame",
    "processing-width",
    "processing-height",
    "maintain-aspect-ratio",
    "symmetric-padding",
    "tensor-buf-pool-size",
    "scaling-buf-pool-size",
    "scaling-filter",
    "scaling-pool-compute-hw",
    "scaling-pool-memory-type",
    "network-input-order",
    "network-input-shape",
    "network-color-format",
    "tensor-data-type",
    "tensor-name",
    "custom-lib-path",
    "custom-tensor-preparation-function",
    "pixel-normalization-factor",
    "mean-file",
    "offsets",
    "src-ids",
    "process-on-roi",
    "process-on-all-objects",
    "roi-params-src-",
    "custom-input-transformation-function",
    "draw-roi",
    "roi-color",
    "operate-on-class-ids",
    "interval",
    "input-object-min-width",
    "input-object-min-height",
    "input-object-max-width",
    "input-object-max-height",
};

static int key_known(const char *k)
{
    if (!k)
        return 0;
    for (size_t i = 0; i < G_N_ELEMENTS(k_keys); i++) {
        const char *pat = k_keys[i];
        size_t n = strlen(pat);
        if (n && pat[n - 1] == '-') {
            if (g_str_has_prefix(k, pat))
                return 1;
        }
        else if (strcmp(k, pat) == 0) {
            return 1;
        }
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

static std::vector<int> split_ints(const char *val)
{
    std::vector<int> out;
    if (!val)
        return out;
    char *dup = g_strdup(val);
    char *save = NULL;
    for (char *tok = strtok_r(dup, ";, \t", &save); tok; tok = strtok_r(NULL, ";, \t", &save)) {
        if (tok[0])
            out.push_back(atoi(tok));
    }
    g_free(dup);
    return out;
}

static std::vector<float> split_floats(const char *val)
{
    std::vector<float> out;
    if (!val)
        return out;
    char *dup = g_strdup(val);
    char *save = NULL;
    for (char *tok = strtok_r(dup, ";, \t", &save); tok; tok = strtok_r(NULL, ";, \t", &save)) {
        if (tok[0])
            out.push_back((float)g_ascii_strtod(tok, NULL));
    }
    g_free(dup);
    return out;
}

void nvdspreprocess_cfg_init(NvDsPreprocessCfg *cfg)
{
    *cfg = NvDsPreprocessCfg();
}

static NvDsPreprocessGroup *ensure_group(NvDsPreprocessCfg *cfg, const char *section)
{
    if (!section || !g_str_has_prefix(section, "group-"))
        return NULL;
    for (auto &g : cfg->groups) {
        if (g.name == section)
            return &g;
    }
    cfg->groups.emplace_back();
    cfg->groups.back().name = section;
    return &cfg->groups.back();
}

static void apply_key(NvDsPreprocessCfg *cfg, const char *section, const char *key, const char *val)
{
    if (section && (strcmp(section, "user-configs") == 0 || strcmp(section, "user-config") == 0)) {
        if (key && key[0] && val)
            cfg->user_configs.emplace_back(key, val);
        /* Custom-lib keys stay in user_configs. Known plugin keys in this
         * section, such as pixel-normalization-factor, still apply. */
        if (!key_known(key))
            return;
    }
    if (!key_known(key)) {
        g_warning("nvdspreprocess: unknown config key '%s' (warn+continue)", key);
        return;
    }
    if (!val)
        return;
    int in_group = section && g_str_has_prefix(section, "group-");
    NvDsPreprocessGroup *grp = in_group ? ensure_group(cfg, section) : NULL;

    if (!in_group) {
        if (strcmp(key, "enable") == 0)
            cfg->enable = atoi(val) != 0;
        else if (strcmp(key, "unique-id") == 0)
            cfg->unique_id = (guint)atoi(val);
        else if (strcmp(key, "gpu-id") == 0)
            cfg->gpu_id = (guint)atoi(val);
        else if (strcmp(key, "process-on-frame") == 0)
            cfg->process_on_frame = atoi(val) != 0;
        else if (strcmp(key, "operate-on-gie-id") == 0)
            cfg->operate_on_gie_id = atoi(val);
        else if (strcmp(key, "target-unique-ids") == 0) {
            cfg->target_unique_ids_str = val;
            cfg->target_unique_ids.clear();
            for (int n : split_ints(val))
                cfg->target_unique_ids.push_back((guint64)n);
        }
        else if (strcmp(key, "processing-width") == 0)
            cfg->processing_width = atoi(val);
        else if (strcmp(key, "processing-height") == 0)
            cfg->processing_height = atoi(val);
        else if (strcmp(key, "maintain-aspect-ratio") == 0)
            cfg->maintain_aspect_ratio = atoi(val) != 0;
        else if (strcmp(key, "symmetric-padding") == 0)
            cfg->symmetric_padding = atoi(val) != 0;
        else if (strcmp(key, "network-input-order") == 0)
            cfg->network_input_order = atoi(val);
        else if (strcmp(key, "network-input-shape") == 0)
            cfg->network_input_shape = split_ints(val);
        else if (strcmp(key, "network-color-format") == 0)
            cfg->network_color_format = atoi(val);
        else if (strcmp(key, "tensor-data-type") == 0)
            cfg->tensor_data_type = atoi(val);
        else if (strcmp(key, "tensor-name") == 0)
            cfg->tensor_name = val;
        else if (strcmp(key, "custom-lib-path") == 0)
            cfg->custom_lib_path = val;
        else if (strcmp(key, "custom-tensor-preparation-function") == 0)
            cfg->custom_tensor_function = val;
        else if (strcmp(key, "pixel-normalization-factor") == 0)
            cfg->pixel_norm = (float)g_ascii_strtod(val, NULL);
        else if (strcmp(key, "offsets") == 0) {
            auto o = split_floats(val);
            for (size_t i = 0; i < 3 && i < o.size(); i++)
                cfg->offsets[i] = o[i];
        }
        return;
    }
    if (!grp)
        return;
    if (strcmp(key, "custom-input-transformation-function") == 0)
        cfg->custom_transform_function = val;
    else if (strcmp(key, "src-ids") == 0)
        grp->src_ids = split_ints(val);
    else if (strcmp(key, "process-on-roi") == 0)
        grp->process_on_roi = atoi(val) != 0;
    else if (strcmp(key, "process-on-all-objects") == 0)
        grp->process_on_all_objects = atoi(val) != 0;
    else if (strcmp(key, "operate-on-class-ids") == 0)
        grp->operate_on_class_ids = split_ints(val);
    else if (strcmp(key, "input-object-min-width") == 0)
        grp->input_object_min_width = atoi(val);
    else if (strcmp(key, "input-object-min-height") == 0)
        grp->input_object_min_height = atoi(val);
    else if (strcmp(key, "input-object-max-width") == 0)
        grp->input_object_max_width = atoi(val);
    else if (strcmp(key, "input-object-max-height") == 0)
        grp->input_object_max_height = atoi(val);
    else if (g_str_has_prefix(key, "roi-params-src-")) {
        int src = atoi(key + strlen("roi-params-src-"));
        auto nums = split_floats(val);
        std::vector<NvDsPreprocessRoi> rs;
        for (size_t i = 0; i + 3 < nums.size(); i += 4) {
            NvDsPreprocessRoi r;
            r.left = nums[i];
            r.top = nums[i + 1];
            r.width = nums[i + 2];
            r.height = nums[i + 3];
            rs.push_back(r);
        }
        grp->rois.emplace_back(src, std::move(rs));
    }
}

static gboolean parse_ini(NvDsPreprocessCfg *cfg, const char *path)
{
    GKeyFile *kf = g_key_file_new();
    GError *err = NULL;
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &err)) {
        g_warning("nvdspreprocess: config load failed: %s", err ? err->message : "?");
        cfg->error_reason = err ? err->message : "INI config load failed";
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
            apply_key(cfg, secs[s], keys[k], val ? val : "");
            g_free(val);
        }
        g_strfreev(keys);
    }
    g_strfreev(secs);
    g_key_file_free(kf);
    return TRUE;
}

static gboolean parse_yaml(NvDsPreprocessCfg *cfg, const char *path)
{
    std::ifstream in(path);
    if (!in) {
        g_warning("nvdspreprocess: cannot open %s", path);
        cfg->error_reason = std::string("cannot open YAML config: ") + path;
        return FALSE;
    }
    std::string section;
    std::string line;
    while (std::getline(in, line)) {
        std::string t = trim(line);
        if (t.empty() || t[0] == '#' || t[0] == '%')
            continue;
        if (t.back() == ':') {
            section = t.substr(0, t.size() - 1);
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
        apply_key(cfg, section.c_str(), key.c_str(), val.c_str());
    }
    return TRUE;
}

gboolean nvdspreprocess_cfg_parse(NvDsPreprocessCfg *cfg, const char *path)
{
    if (!cfg || !path || !path[0])
        return FALSE;
    nvdspreprocess_cfg_init(cfg);
    size_t n = strlen(path);
    gboolean ok;
    if ((n > 4 && strcmp(path + n - 4, ".yml") == 0) ||
        (n > 5 && strcmp(path + n - 5, ".yaml") == 0))
        ok = parse_yaml(cfg, path);
    else
        ok = parse_ini(cfg, path);
    const bool sequence = cfg->custom_tensor_function == "CustomSequenceTensorPreparation" &&
                          !cfg->custom_lib_path.empty() && cfg->custom_transform_function.empty();
    /* CustomTensorPreparation is the in-tree open ABI (initLib /
     * CustomAsyncTransformation / CustomTensorPreparation). Only a different
     * callback name is the historical CUDA NvBufSurface ABI, which stays rejected. */
    const bool open_abi = cfg->custom_tensor_function == "CustomTensorPreparation" &&
                          !cfg->custom_lib_path.empty();
    if (sequence) {
        cfg->sequence_custom = TRUE;
    }
    else if (!open_abi &&
             (!cfg->custom_lib_path.empty() || !cfg->custom_tensor_function.empty() ||
              !cfg->custom_transform_function.empty())) {
        const char *key = "custom-lib-path";
        if (!cfg->custom_tensor_function.empty())
            key = "custom-tensor-preparation-function";
        else if (!cfg->custom_transform_function.empty())
            key = "custom-input-transformation-function";
        g_warning("nvdspreprocess: '%s' requires the unsupported CUDA custom callback ABI", key);
        cfg->unsupported_custom_callback = TRUE;
        cfg->error_reason = std::string("unsupported CUDA custom callback ABI: ") + key;
    }
    if (ok && cfg->sequence_custom && cfg->network_input_shape.size() != 5) {
        g_warning("nvdspreprocess: sequence tensor shape must have five dimensions");
        cfg->error_reason = "sequence tensor shape must have five dimensions";
        ok = FALSE;
    }
    if (ok && !cfg->sequence_custom &&
        !(cfg->network_input_shape.empty() || cfg->network_input_shape.size() == 3 ||
          cfg->network_input_shape.size() == 4)) {
        g_warning("nvdspreprocess: tensor shape must have three or four dimensions");
        cfg->error_reason = "tensor shape must have three or four dimensions";
        ok = FALSE;
    }
    for (int dim : cfg->network_input_shape) {
        if (dim <= 0) {
            g_warning("nvdspreprocess: tensor dimensions must be positive");
            cfg->error_reason = "tensor dimensions must be positive";
            ok = FALSE;
        }
    }
    const int max_order = cfg->sequence_custom ? 2 : 1;
    if (cfg->network_input_order < 0 || cfg->network_input_order > max_order ||
        cfg->network_color_format < 0 || cfg->network_color_format > 2 ||
        cfg->tensor_data_type < 0 || cfg->tensor_data_type > 7) {
        g_warning("nvdspreprocess: unsupported tensor layout, color format, or data type");
        cfg->error_reason = "unsupported tensor layout, color format, or data type";
        ok = FALSE;
    }
    if (ok && cfg->sequence_custom && cfg->network_input_shape.size() == 5) {
        cfg->processing_height = cfg->network_input_shape[3];
        cfg->processing_width = cfg->network_input_shape[4];
    }
    else if (ok && cfg->network_input_shape.size() >= 4) {
        if (cfg->network_input_order == 0) {
            cfg->processing_height = cfg->network_input_shape[2];
            cfg->processing_width = cfg->network_input_shape[3];
        }
        else if (cfg->network_input_order == 1) {
            cfg->processing_height = cfg->network_input_shape[1];
            cfg->processing_width = cfg->network_input_shape[2];
        }
    }
    if (ok && !cfg->custom_lib_path.empty()) {
        /* Sequence keeps its own function name and does not require the .so
         * at parse time. The open ABI still requires CustomTensorPreparation. */
        if (!cfg->sequence_custom && cfg->custom_tensor_function != "CustomTensorPreparation") {
            g_warning("nvdspreprocess: custom tensor function must be CustomTensorPreparation");
            cfg->error_reason = "custom tensor function must be CustomTensorPreparation";
            ok = FALSE;
        }
        if (ok && !cfg->sequence_custom && !cfg->custom_transform_function.empty() &&
            cfg->custom_transform_function != "CustomAsyncTransformation") {
            g_warning("nvdspreprocess: custom transform function must be CustomAsyncTransformation");
            cfg->error_reason = "custom transform function must be CustomAsyncTransformation";
            ok = FALSE;
        }
        if (ok && !cfg->sequence_custom) {
            std::string lib = cfg->custom_lib_path;
            if (lib[0] != '/') {
                std::string dir(path);
                std::string::size_type slash = dir.rfind('/');
                if (slash != std::string::npos)
                    lib = dir.substr(0, slash + 1) + lib;
            }
            if (access(lib.c_str(), R_OK) != 0) {
                /* Stock configs name NVIDIA's libcustom2d_preprocess.so. When
                 * that install is absent, use the same basename from
                 * GST_PLUGIN_PATH (the open stand-in built next to the plugins). */
                std::string base = lib;
                std::string::size_type slash = base.rfind('/');
                if (slash != std::string::npos)
                    base = base.substr(slash + 1);
                std::string found;
                const char *plugin_path = g_getenv("GST_PLUGIN_PATH");
                if (plugin_path && base == "libcustom2d_preprocess.so") {
                    gchar **entries = g_strsplit(plugin_path, G_SEARCHPATH_SEPARATOR_S, -1);
                    for (guint i = 0; entries && entries[i] && found.empty(); i++) {
                        if (!entries[i][0])
                            continue;
                        std::string candidate = std::string(entries[i]) + "/" + base;
                        if (access(candidate.c_str(), R_OK) == 0)
                            found = candidate;
                    }
                    g_strfreev(entries);
                }
                if (found.empty()) {
                    g_warning("nvdspreprocess: custom library missing: %s", lib.c_str());
                    cfg->error_reason = std::string("custom library missing: ") + lib;
                    ok = FALSE;
                }
                else
                    cfg->custom_lib_path = found;
            }
            else
                cfg->custom_lib_path = lib;
        }
    }
    else if (ok && !cfg->custom_tensor_function.empty()) {
        cfg->error_reason = "custom tensor function set without custom-lib-path";
        ok = FALSE;
    }
    if (ok)
        cfg->config_path = path;
    return ok && !cfg->unsupported_custom_callback;
}
