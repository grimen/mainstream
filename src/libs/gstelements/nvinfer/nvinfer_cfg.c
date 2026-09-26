/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinfer INI reader. Keys are the A5 union in nvinfer-config-keys.txt.
 * Unknown keys: warn + continue (fork parsers). No invented keys.
 */
#include "nvinfer_cfg.h"

#include <errno.h>
#include <float.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* From docs/research/contracts/nvinfer-config-keys.txt (quotes stripped). */
static const char *k_keys[] = {
    "all",
    "auto-inc-mem",
    "batch-size",
    "bg-color",
    "border-color",
    "class-attrs-",
    "class-attrs-all",
    "classifier-async-mode",
    "classifier-threshold",
    "classifier-type",
    "clip-object-outside-roi",
    "cluster-mode",
    "config-file-path",
    "crop-objects-to-roi-boundary",
    "custom-lib-path",
    "custom-network-config",
    "dbscan-min-score",
    "detected-max-h",
    "detected-max-w",
    "detected-min-h",
    "detected-min-w",
    "disable-output-host-copy",
    "dump-input-tensor",
    "dump-output-tensor",
    "dynamic-properties",
    "enable-dla",
    "engine-create-func-name",
    "eps",
    "filter-out-class-ids",
    "force-implicit-batch-dim",
    "gie-unique-id",
    "gpu-id",
    "group-threshold",
    "height",
    "infer-dims",
    "infer-on-class-ids",
    "infer-on-gie-id",
    "input-object-max-height",
    "input-object-max-width",
    "input-object-min-height",
    "input-object-min-width",
    "input-tensor-from-meta",
    "input-tensor-meta",
    "int8-calib-file",
    "interval",
    "ip-tensor-file",
    "labelfile-path",
    "layer-device-precision",
    "maintain-aspect-ratio",
    "max-gpu-mem-per",
    "mean-file",
    "model-color-format",
    "model-engine-file",
    "model-file",
    "model-updated",
    "net-scale-factor",
    "network-input-order",
    "network-mode",
    "network-type",
    "nms-iou-threshold",
    "num-detected-classes",
    "nvinfer",
    "nvinfer-input-queue-thread",
    "nvinfer-output-thread",
    "offsets",
    "onnx-file",
    "op-tensor-files",
    "operate-on-class-ids",
    "operate-on-gie-id",
    "output-blob-names",
    "output-instance-mask",
    "output-io-formats",
    "output-tensor-meta",
    "overwrite-input-tensor",
    "overwrite-output-tensor",
    "parse-bbox-func-name",
    "parse-bbox-instance-mask-func-name",
    "parse-classifier-func-name",
    "parse-segmentation-func-name",
    "post-cluster-threshold",
    "pre-cluster-threshold",
    "primary",
    "process-mode",
    "property",
    "proto-file",
    "raw-output-file-write",
    "raw-output-generated-callback",
    "raw-output-generated-userdata",
    "roi-bottom-offset",
    "roi-top-offset",
    "scaling-compute-hw",
    "scaling-filter",
    "secondary",
    "secondary-reinfer-interval",
    "segmentation-output-order",
    "segmentation-threshold",
    "sink",
    "src",
    "stabilize-buffer-count",
    "strongly-typed",
    "symmetric-padding",
    "tensor-meta-pool-size",
    "tlt-encoded-model",
    "tlt-model-key",
    "topk",
    "uff-file",
    "uff-input-blob-name",
    "uff-input-order",
    "unique-id",
    "use-dla-core",
    "w",
    "warmup-engine",
    "width",
    "workspace-size",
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

static void resolve_path(char *dst, size_t n, const char *dir, const char *val)
{
    if (!val || !val[0]) {
        dst[0] = 0;
        return;
    }
    if (val[0] == '/')
        g_strlcpy(dst, val, n);
    else
        g_snprintf(dst, n, "%s/%s", dir && dir[0] ? dir : ".", val);
}

static int parse_uint(const char *s, guint *out)
{
    char *end = NULL;
    unsigned long v;
    if (!s || !out || !s[0] || s[0] == '-')
        return 0;
    errno = 0;
    v = strtoul(s, &end, 10);
    if (end == s || *end || errno == ERANGE || v > G_MAXUINT)
        return 0;
    *out = (guint)v;
    return 1;
}

static int parse_int(const char *s, gint *out)
{
    char *end = NULL;
    long v;
    if (!s || !out || !s[0])
        return 0;
    errno = 0;
    v = strtol(s, &end, 10);
    if (end == s || *end || errno == ERANGE || v < G_MININT || v > G_MAXINT)
        return 0;
    *out = (gint)v;
    return 1;
}

static int parse_float(const char *s, gfloat *out)
{
    char *end = NULL;
    double v;
    if (!s || !out || !s[0])
        return 0;
    errno = 0;
    v = strtod(s, &end);
    if (end == s || *end || errno == ERANGE || !isfinite(v) || fabs(v) > FLT_MAX)
        return 0;
    *out = (gfloat)v;
    return 1;
}

static gboolean key_in(const char *key, const char *const *keys, size_t n)
{
    for (size_t i = 0; i < n; i++)
        if (strcmp(key, keys[i]) == 0)
            return TRUE;
    return FALSE;
}

/* The open A5 corpus rejects malformed values for numeric config keys.
 * Validate complete values before mutating a candidate config. */
static gboolean valid_numeric_value(const char *key, const char *val)
{
    static const char *const uint_keys[] = {
        "batch-size", "gie-unique-id", "unique-id", "gpu-id", "interval",
        "network-mode", "network-type", "num-detected-classes", "cluster-mode",
        "process-mode", "input-object-min-width", "input-object-min-height",
        "input-object-max-width", "input-object-max-height", "model-color-format",
        "network-input-order",
    };
    static const char *const int_keys[] = {
        "group-threshold", "operate-on-gie-id", "infer-on-gie-id", "topk",
    };
    static const char *const float_keys[] = {
        "eps", "dbscan-min-score", "classifier-threshold", "net-scale-factor",
        "pre-cluster-threshold", "nms-iou-threshold",
    };
    guint u;
    gint v;
    gfloat f;
    if (key_in(key, uint_keys, G_N_ELEMENTS(uint_keys)))
        return parse_uint(val, &u) && (strcmp(key, "batch-size") != 0 || u > 0);
    if (key_in(key, int_keys, G_N_ELEMENTS(int_keys)))
        return parse_int(val, &v) && (strcmp(key, "group-threshold") != 0 || v >= 0);
    if (key_in(key, float_keys, G_N_ELEMENTS(float_keys)))
        return parse_float(val, &f);
    if (strcmp(key, "infer-dims") == 0) {
        gchar **parts = g_strsplit_set(val, ";xX,", -1);
        gboolean valid = g_strv_length(parts) == 3;
        for (guint i = 0; valid && i < 3; i++)
            valid = parse_int(parts[i], &v) && v > 0;
        g_strfreev(parts);
        return valid;
    }
    if (strcmp(key, "offsets") == 0) {
        gchar **parts = g_strsplit_set(val, ";,", -1);
        guint n = g_strv_length(parts);
        gboolean valid = n > 0 && n <= NVINFER_CFG_MAX_OFFSETS;
        for (guint i = 0; valid && i < n; i++)
            valid = parse_float(parts[i], &f);
        g_strfreev(parts);
        return valid;
    }
    return TRUE;
}

static void load_labels(NvInferCfg *cfg)
{
    gchar *text = NULL;
    gsize n = 0;
    for (guint i = 0; i < cfg->n_labels; i++)
        g_free(cfg->labels[i]);
    g_free(cfg->labels);
    cfg->labels = NULL;
    cfg->n_labels = 0;
    if (!cfg->label_path[0])
        return;
    if (!g_file_get_contents(cfg->label_path, &text, &n, NULL) || !text)
        return;
    gchar **lines = g_strsplit(text, "\n", -1);
    g_free(text);
    guint cap = 0;
    for (gchar **p = lines; *p; p++) {
        g_strstrip(*p);
        if (!(*p)[0])
            continue;
        if (cfg->n_labels == cap) {
            cap = cap ? cap * 2 : 16;
            cfg->labels = g_realloc(cfg->labels, cap * sizeof(gchar *));
        }
        cfg->labels[cfg->n_labels++] = g_strdup(*p);
        if (cfg->n_labels >= NVINFER_CFG_MAX_LABELS)
            break;
    }
    g_strfreev(lines);
}

void nvinfer_cfg_init(NvInferCfg *cfg)
{
    if (!cfg)
        return;
    memset(cfg, 0, sizeof *cfg);
    cfg->batch_size = 1;
    cfg->unique_id = 15;
    cfg->gpu_id = 0;
    cfg->interval = 0;
    cfg->network_mode = 0;
    cfg->network_type = 0;
    cfg->num_classes = 0;
    cfg->cluster_mode = 2;
    cfg->group_threshold = 0;
    cfg->eps = 0.7f;
    cfg->dbscan_min_score = 0.f;
    cfg->process_mode = 1;
    cfg->operate_on_gie_id = -1;
    cfg->n_operate_on_class_ids = 0;
    cfg->classifier_threshold = 0.f;
    cfg->min_input_object_width = 0;
    cfg->min_input_object_height = 0;
    cfg->max_input_object_width = 0;
    cfg->max_input_object_height = 0;
    cfg->net_scale = 1.f;
    cfg->color_format = 0;
    cfg->infer_c = 0;
    cfg->infer_h = 0;
    cfg->infer_w = 0;
    cfg->precluster = 0.2f;
    cfg->nms_iou = 0.5f;
    cfg->topk = 20;
}

void nvinfer_cfg_clear(NvInferCfg *cfg)
{
    if (!cfg)
        return;
    for (guint i = 0; i < cfg->n_labels; i++)
        g_free(cfg->labels[i]);
    g_free(cfg->labels);
    cfg->labels = NULL;
    cfg->n_labels = 0;
}

void nvinfer_cfg_parse_class_ids(NvInferCfg *cfg, const gchar *val)
{
    gchar **parts;
    if (!cfg)
        return;
    cfg->n_operate_on_class_ids = 0;
    if (!val || !val[0])
        return;
    parts = g_strsplit_set(val, ";,: \t", -1);
    for (gchar **p = parts; *p && cfg->n_operate_on_class_ids < NVINFER_CFG_MAX_CLASS_IDS; p++) {
        gint id;
        if (!(*p)[0])
            continue;
        if (parse_int(*p, &id))
            cfg->operate_on_class_ids[cfg->n_operate_on_class_ids++] = id;
    }
    g_strfreev(parts);
}

gboolean nvinfer_cfg_select_object(const NvInferCfg *cfg, gint unique_component_id, gint class_id,
                                   gfloat width, gfloat height)
{
    if (!cfg)
        return FALSE;
    if (width < 1.f || height < 1.f)
        return FALSE;
    if (cfg->operate_on_gie_id > -1 && unique_component_id != cfg->operate_on_gie_id)
        return FALSE;
    if (width < (gfloat)cfg->min_input_object_width)
        return FALSE;
    if (height < (gfloat)cfg->min_input_object_height)
        return FALSE;
    if (cfg->max_input_object_width > 0 && width > (gfloat)cfg->max_input_object_width)
        return FALSE;
    if (cfg->max_input_object_height > 0 && height > (gfloat)cfg->max_input_object_height)
        return FALSE;
    if (cfg->n_operate_on_class_ids > 0) {
        guint i;
        for (i = 0; i < cfg->n_operate_on_class_ids; i++) {
            if (cfg->operate_on_class_ids[i] == class_id)
                break;
        }
        if (i == cfg->n_operate_on_class_ids)
            return FALSE;
    }
    return TRUE;
}

static gboolean apply_key(NvInferCfg *cfg, const char *dir, const char *key, const char *val)
{
    if (!key_known(key)) {
        g_warning("nvinfer: unknown config key '%s' (not in nvinfer-config-keys.txt)", key);
        return TRUE;
    }
    if (!val)
        return TRUE;
    if (!valid_numeric_value(key, val))
        return FALSE;
    if (strcmp(key, "onnx-file") == 0)
        resolve_path(cfg->onnx_file, sizeof cfg->onnx_file, dir, val);
    else if (strcmp(key, "model-engine-file") == 0)
        resolve_path(cfg->engine_file, sizeof cfg->engine_file, dir, val);
    else if (strcmp(key, "labelfile-path") == 0)
        resolve_path(cfg->label_path, sizeof cfg->label_path, dir, val);
    else if (strcmp(key, "batch-size") == 0)
        parse_uint(val, &cfg->batch_size);
    else if (strcmp(key, "gie-unique-id") == 0 || strcmp(key, "unique-id") == 0)
        parse_uint(val, &cfg->unique_id);
    else if (strcmp(key, "gpu-id") == 0)
        parse_uint(val, &cfg->gpu_id);
    else if (strcmp(key, "interval") == 0)
        parse_uint(val, &cfg->interval);
    else if (strcmp(key, "network-mode") == 0)
        parse_uint(val, &cfg->network_mode);
    else if (strcmp(key, "network-type") == 0)
        parse_uint(val, &cfg->network_type);
    else if (strcmp(key, "num-detected-classes") == 0)
        parse_uint(val, &cfg->num_classes);
    else if (strcmp(key, "cluster-mode") == 0)
        parse_uint(val, &cfg->cluster_mode);
    else if (strcmp(key, "group-threshold") == 0) {
        gint v;
        if (parse_int(val, &v) && v >= 0)
            cfg->group_threshold = v;
    }
    else if (strcmp(key, "eps") == 0)
        parse_float(val, &cfg->eps);
    else if (strcmp(key, "dbscan-min-score") == 0)
        parse_float(val, &cfg->dbscan_min_score);
    else if (strcmp(key, "process-mode") == 0)
        parse_uint(val, &cfg->process_mode);
    else if (strcmp(key, "operate-on-gie-id") == 0 || strcmp(key, "infer-on-gie-id") == 0)
        parse_int(val, &cfg->operate_on_gie_id);
    else if (strcmp(key, "operate-on-class-ids") == 0 || strcmp(key, "infer-on-class-ids") == 0)
        nvinfer_cfg_parse_class_ids(cfg, val);
    else if (strcmp(key, "classifier-threshold") == 0)
        parse_float(val, &cfg->classifier_threshold);
    else if (strcmp(key, "input-object-min-width") == 0)
        parse_uint(val, &cfg->min_input_object_width);
    else if (strcmp(key, "input-object-min-height") == 0)
        parse_uint(val, &cfg->min_input_object_height);
    else if (strcmp(key, "input-object-max-width") == 0)
        parse_uint(val, &cfg->max_input_object_width);
    else if (strcmp(key, "input-object-max-height") == 0)
        parse_uint(val, &cfg->max_input_object_height);
    else if (strcmp(key, "net-scale-factor") == 0)
        parse_float(val, &cfg->net_scale);
    else if (strcmp(key, "model-color-format") == 0)
        parse_uint(val, &cfg->color_format);
    else if (strcmp(key, "network-input-order") == 0)
        parse_uint(val, &cfg->network_input_order);
    else if (strcmp(key, "maintain-aspect-ratio") == 0)
        cfg->maintain_aspect = atoi(val) != 0;
    else if (strcmp(key, "symmetric-padding") == 0)
        cfg->symmetric_padding = atoi(val) != 0;
    else if (strcmp(key, "output-tensor-meta") == 0)
        cfg->output_tensor_meta = atoi(val) != 0;
    else if (strcmp(key, "output-instance-mask") == 0)
        cfg->output_instance_mask = atoi(val) != 0;
    else if (strcmp(key, "pre-cluster-threshold") == 0)
        parse_float(val, &cfg->precluster);
    else if (strcmp(key, "nms-iou-threshold") == 0)
        parse_float(val, &cfg->nms_iou);
    else if (strcmp(key, "topk") == 0)
        parse_int(val, &cfg->topk);
    else if (strcmp(key, "offsets") == 0) {
        gchar **parts = g_strsplit_set(val, ";,", -1);
        cfg->n_offsets = 0;
        for (gchar **p = parts; *p && cfg->n_offsets < NVINFER_CFG_MAX_OFFSETS; p++) {
            gfloat f;
            if (parse_float(*p, &f))
                cfg->offsets[cfg->n_offsets++] = f;
        }
        g_strfreev(parts);
    }
    else if (strcmp(key, "infer-dims") == 0) {
        gchar **parts = g_strsplit_set(val, ";xX,", -1);
        gint nums[3] = {0, 0, 0};
        int n = 0;
        for (gchar **p = parts; *p && n < 3; p++) {
            if (parse_int(*p, &nums[n]))
                n++;
        }
        g_strfreev(parts);
        if (n == 3) {
            cfg->infer_c = nums[0];
            cfg->infer_h = nums[1];
            cfg->infer_w = nums[2];
        }
    }
    else if (strcmp(key, "custom-lib-path") == 0)
        resolve_path(cfg->custom_lib_path, sizeof cfg->custom_lib_path, dir, val);
    else if (strcmp(key, "parse-bbox-func-name") == 0)
        g_strlcpy(cfg->parse_bbox_func_name, val, sizeof cfg->parse_bbox_func_name);
    else if (strcmp(key, "parse-bbox-instance-mask-func-name") == 0)
        g_strlcpy(cfg->parse_bbox_instance_mask_func_name, val,
                  sizeof cfg->parse_bbox_instance_mask_func_name);
    else if (strcmp(key, "int8-calib-file") == 0)
        resolve_path(cfg->int8_calib_file, sizeof cfg->int8_calib_file, dir, val);
    /* Remaining known keys: accepted no-op (TRT/DLA/uff/tlt, …). */
    return TRUE;
}

gboolean nvinfer_cfg_parse_ini(NvInferCfg *cfg, const gchar *path, GError **err)
{
    GKeyFile *kf;
    gchar *dir;
    gchar **groups;
    gsize ng = 0;
    gboolean ok = TRUE;
    NvInferCfg next;

    if (!cfg || !path)
        return FALSE;
    kf = g_key_file_new();
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, err)) {
        g_key_file_free(kf);
        return FALSE;
    }
    nvinfer_cfg_init(&next);
    dir = g_path_get_dirname(path);
    groups = g_key_file_get_groups(kf, &ng);
    for (gsize g = 0; g < ng; g++) {
        const gchar *grp = groups[g];
        gchar **keys;
        gsize nk = 0;
        if (!grp)
            continue;
        if (strcmp(grp, "property") != 0 && !g_str_has_prefix(grp, "class-attrs-"))
            continue;
        keys = g_key_file_get_keys(kf, grp, &nk, NULL);
        if (!keys)
            continue;
        for (gsize i = 0; i < nk; i++) {
            gchar *val = g_key_file_get_value(kf, grp, keys[i], NULL);
            if (val) {
                g_strstrip(val);
                if (!apply_key(&next, dir, keys[i], val)) {
                    g_set_error(err, g_quark_from_static_string("nvinfer-config-error"), 1,
                                "Invalid value for [%s] %s: '%s'", grp, keys[i], val);
                    ok = FALSE;
                }
                g_free(val);
            }
            if (!ok)
                break;
        }
        g_strfreev(keys);
        if (!ok)
            break;
    }
    g_strfreev(groups);
    g_free(dir);
    g_key_file_free(kf);
    if (!ok) {
        nvinfer_cfg_clear(&next);
        return FALSE;
    }

    if (next.onnx_file[0] == 0 && next.engine_file[0]) {
        const char *e = next.engine_file;
        size_t n = strlen(e);
        if ((n > 5 && strcmp(e + n - 5, ".onnx") == 0) || (n > 4 && strcmp(e + n - 4, ".mxr") == 0))
            g_strlcpy(next.onnx_file, e, sizeof next.onnx_file);
    }
    load_labels(&next);
    if (next.int8_calib_file[0])
        g_warning("nvinfer: int8-calib-file is unused (v1 is manual MIGraphX quantize, "
                  "not a TRT calibrator)");
    nvinfer_cfg_clear(cfg);
    *cfg = next;
    return TRUE;
}

ProviderPrecision nvinfer_cfg_provider_precision(const NvInferCfg *cfg)
{
    if (!cfg)
        return NV_PROV_FP32;
    if (cfg->network_mode == 1)
        return NV_PROV_INT8;
    if (cfg->network_mode == 2)
        return NV_PROV_FP16;
    return NV_PROV_FP32;
}

void nvinfer_cfg_to_provider(const NvInferCfg *cfg, ProviderConfig *pc)
{
    if (!pc)
        return;
    memset(pc, 0, sizeof *pc);
    if (!cfg)
        return;
    pc->model_path = cfg->onnx_file[0] ? cfg->onnx_file : NULL;
    pc->precision = nvinfer_cfg_provider_precision(cfg);
    pc->batch_mode = 0;
    pc->gpu_id = (int)cfg->gpu_id;
}
