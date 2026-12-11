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

/* YAML loader keeps the same GKeyFile interpretation and validation path. */
gboolean nvinfer_cfg_load_yaml(const gchar *path, GKeyFile *kf, GError **err);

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
    "minBoxes",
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
    "threshold",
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

/* mainstream change: frozen configs name /opt and /workspace. The
 * config bytes stay unchanged; open paths follow the two environment roots. */
static void rewrite_closed_prefix(char *dst, size_t n)
{
    static const char *const prefix[] = {"/opt/nvidia/deepstream/deepstream", "/workspace"};
    static const char *const env[] = {"MAINSTREAM_SAMPLE_ROOT", "MAINSTREAM_WORKSPACE"};
    size_t i;
    if (!dst || !dst[0])
        return;
    for (i = 0; i < G_N_ELEMENTS(prefix); i++) {
        const char *root = g_getenv(env[i]);
        size_t pn = strlen(prefix[i]);
        gchar *joined;
        if (!root || !root[0] || strncmp(dst, prefix[i], pn) != 0)
            continue;
        if (dst[pn] != '\0' && dst[pn] != '/')
            continue;
        if (dst[pn] == '\0') {
            g_strlcpy(dst, root, n);
            return;
        }
        joined = g_build_filename(root, dst + pn + 1, NULL);
        g_strlcpy(dst, joined, n);
        g_free(joined);
        return;
    }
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
    rewrite_closed_prefix(dst, n);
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

static int parse_bool(const char *s, gboolean *out)
{
    if (!s || !out)
        return 0;
    if (strcmp(s, "1") == 0 || g_ascii_strcasecmp(s, "true") == 0) {
        *out = TRUE;
        return 1;
    }
    if (strcmp(s, "0") == 0 || g_ascii_strcasecmp(s, "false") == 0) {
        *out = FALSE;
        return 1;
    }
    return 0;
}

static int parse_rgba(const char *s, gfloat out[4])
{
    gchar **parts = g_strsplit_set(s, ";,", -1);
    gboolean ok = g_strv_length(parts) == 4;
    for (guint i = 0; ok && i < 4; i++)
        ok = parse_float(parts[i], &out[i]) && out[i] >= 0.f && out[i] <= 1.f;
    g_strfreev(parts);
    return ok;
}

static gboolean parse_output_names(NvInferCfg *cfg, const char *val)
{
    gchar **parts = g_strsplit(val, ";", -1);
    guint n = g_strv_length(parts);
    gboolean ok = n > 0 && n <= NVINFER_CFG_MAX_OUTPUT_NAMES;
    for (guint i = 0; ok && i < n; i++) {
        gchar *name = g_strstrip(parts[i]);
        ok = name[0] && strlen(name) < NVINFER_CFG_OUTPUT_NAME_MAX;
        for (guint j = 0; ok && j < i; j++)
            ok = strcmp(name, cfg->output_blob_names[j]) != 0;
        if (ok)
            g_strlcpy(cfg->output_blob_names[i], name, NVINFER_CFG_OUTPUT_NAME_MAX);
    }
    cfg->n_output_blob_names = ok ? n : 0;
    g_strfreev(parts);
    return ok;
}

static gboolean parse_output_files(NvInferCfg *cfg, const char *dir, const char *val)
{
    gchar **parts = g_strsplit(val, ";", -1);
    guint n = g_strv_length(parts);
    gboolean ok = n > 0 && n <= NVINFER_CFG_MAX_OUTPUT_NAMES;
    gchar **files = g_new0(gchar *, n + 1);
    for (guint i = 0; ok && i < n; i++) {
        gchar *path = g_strstrip(parts[i]);
        ok = path[0] != 0;
        if (ok)
            files[i] =
                g_path_is_absolute(path) ? g_strdup(path) : g_build_filename(dir, path, NULL);
    }
    if (ok) {
        g_strfreev(cfg->op_tensor_files);
        cfg->op_tensor_files = files;
        cfg->n_op_tensor_files = n;
    }
    else
        g_strfreev(files);
    g_strfreev(parts);
    return ok;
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
        "batch-size",
        "gie-unique-id",
        "unique-id",
        "gpu-id",
        "interval",
        "stabilize-buffer-count",
        "network-mode",
        "network-type",
        "num-detected-classes",
        "cluster-mode",
        "process-mode",
        "secondary-reinfer-interval",
        "roi-top-offset",
        "roi-bottom-offset",
        "input-object-min-width",
        "input-object-min-height",
        "input-object-max-width",
        "input-object-max-height",
        "model-color-format",
        "network-input-order",
        "detected-min-w",
        "detected-min-h",
        "detected-max-w",
        "detected-max-h",
        "tensor-meta-pool-size",
        "scaling-compute-hw",
        "scaling-filter",
        "segmentation-output-order",
    };
    static const char *const int_keys[] = {
        "group-threshold", "operate-on-gie-id", "infer-on-gie-id", "topk", "minBoxes",
    };
    static const char *const float_keys[] = {
        "eps",
        "dbscan-min-score",
        "classifier-threshold",
        "net-scale-factor",
        "pre-cluster-threshold",
        "post-cluster-threshold",
        "nms-iou-threshold",
        "max-gpu-mem-per",
        "segmentation-threshold",
        "threshold",
    };
    guint u;
    gint v;
    gfloat f;
    gboolean b;
    gfloat color[4];
    if (key_in(key, uint_keys, G_N_ELEMENTS(uint_keys))) {
        if (!parse_uint(val, &u) || (strcmp(key, "batch-size") == 0 && u == 0))
            return FALSE;
        if (strcmp(key, "cluster-mode") == 0)
            return u <= 4;
        if (strcmp(key, "process-mode") == 0)
            return u == 1 || u == 2;
        if (strcmp(key, "network-mode") == 0)
            return u <= 2;
        if (strcmp(key, "network-type") == 0)
            return u <= 3 || u == 100;
        if (strcmp(key, "model-color-format") == 0)
            return u <= 2;
        if (strcmp(key, "network-input-order") == 0)
            return u <= 1;
        if (strcmp(key, "scaling-compute-hw") == 0)
            return u <= 2;
        if (strcmp(key, "scaling-filter") == 0 || strcmp(key, "segmentation-output-order") == 0)
            return u <= 1;
        return TRUE;
    }
    if (key_in(key, int_keys, G_N_ELEMENTS(int_keys)))
        return parse_int(val, &v) &&
               ((strcmp(key, "group-threshold") != 0 && strcmp(key, "minBoxes") != 0) || v >= 0);
    if (key_in(key, float_keys, G_N_ELEMENTS(float_keys))) {
        if (!parse_float(val, &f))
            return FALSE;
        if (strcmp(key, "nms-iou-threshold") == 0)
            return f >= 0.f && f <= 1.f;
        if (strcmp(key, "pre-cluster-threshold") == 0 ||
            strcmp(key, "post-cluster-threshold") == 0 || strcmp(key, "eps") == 0 ||
            strcmp(key, "dbscan-min-score") == 0 || strcmp(key, "segmentation-threshold") == 0 ||
            strcmp(key, "threshold") == 0)
            return f >= 0.f;
        if (strcmp(key, "max-gpu-mem-per") == 0)
            return f >= 0.f && f <= 100.f;
        return TRUE;
    }
    if (strcmp(key, "maintain-aspect-ratio") == 0 || strcmp(key, "symmetric-padding") == 0)
        return parse_bool(val, &b);
    if (strcmp(key, "input-tensor-from-meta") == 0 || strcmp(key, "input-tensor-meta") == 0)
        return parse_bool(val, &b);
    if (strcmp(key, "classifier-async-mode") == 0 || strcmp(key, "clip-object-outside-roi") == 0 ||
        strcmp(key, "crop-objects-to-roi-boundary") == 0)
        return parse_bool(val, &b);
    if (strcmp(key, "raw-output-file-write") == 0)
        return parse_bool(val, &b);
    if (strcmp(key, "dump-input-tensor") == 0 || strcmp(key, "dump-output-tensor") == 0 ||
        strcmp(key, "overwrite-input-tensor") == 0 || strcmp(key, "overwrite-output-tensor") == 0)
        return parse_uint(val, &u) && u <= 1;
    if (strcmp(key, "output-tensor-meta") == 0)
        return parse_bool(val, &b);
    if (strcmp(key, "output-instance-mask") == 0 || strcmp(key, "auto-inc-mem") == 0 ||
        strcmp(key, "disable-output-host-copy") == 0 || strcmp(key, "warmup-engine") == 0)
        return parse_bool(val, &b);
    if (strcmp(key, "border-color") == 0 || strcmp(key, "bg-color") == 0)
        return parse_rgba(val, color);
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
        if (n > 1 && parts[n - 1][0] == '\0')
            n--;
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
    g_free(cfg->label_rows);
    cfg->label_rows = NULL;
    cfg->n_label_rows = 0;
    if (!cfg->label_path[0])
        return;
    if (!g_file_get_contents(cfg->label_path, &text, &n, NULL) || !text)
        return;
    gchar **lines = g_strsplit(text, "\n", -1);
    g_free(text);
    guint cap = 0;
    cfg->label_rows = g_new0(guint, g_strv_length(lines) + 1);
    for (gchar **p = lines; *p; p++) {
        g_strstrip(*p);
        if (!(*p)[0])
            continue;
        cfg->label_rows[cfg->n_label_rows++] = cfg->n_labels;
        /* The action sample ships one semicolon-separated class line. */
        gchar **parts = g_strsplit(*p, ";", -1);
        for (gchar **q = parts; q && *q; q++) {
            g_strstrip(*q);
            if (!(*q)[0])
                continue;
            if (cfg->n_labels == cap) {
                cap = cap ? cap * 2 : 16;
                cfg->labels = g_realloc(cfg->labels, cap * sizeof(gchar *));
            }
            cfg->labels[cfg->n_labels++] = g_strdup(*q);
            if (cfg->n_labels >= NVINFER_CFG_MAX_LABELS)
                break;
        }
        g_strfreev(parts);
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
    cfg->secondary_reinfer_interval = G_MAXINT;
    cfg->clip_object_outside_roi = TRUE;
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
    cfg->postcluster = 0.f;
    cfg->nms_iou = 0.5f;
    cfg->topk = 20;
    cfg->segmentation_threshold = 0.5f;
    cfg->min_boxes = -1;
    /* NvDsInferContext_ResetInitParams sets autoIncMem = 1. A fixed pool is
     * only the explicit auto-inc-mem=0 case. */
    cfg->auto_inc_mem = TRUE;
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
    g_free(cfg->label_rows);
    cfg->label_rows = NULL;
    cfg->n_label_rows = 0;
    g_strfreev(cfg->op_tensor_files);
    cfg->op_tensor_files = NULL;
    cfg->n_op_tensor_files = 0;
}

static void parse_class_ids(const gchar *val, gint *ids, guint *count)
{
    gchar **parts;
    *count = 0;
    if (!val || !val[0])
        return;
    parts = g_strsplit_set(val, ";,: \t", -1);
    for (gchar **p = parts; *p && *count < NVINFER_CFG_MAX_CLASS_IDS; p++) {
        gint id;
        if (!(*p)[0])
            continue;
        if (parse_int(*p, &id))
            ids[(*count)++] = id;
    }
    g_strfreev(parts);
}

static gboolean parse_config_class_ids(const gchar *val, gint *ids, guint *count)
{
    gchar **parts = g_strsplit_set(val, ";,: \t", -1);
    guint n = 0;
    gboolean ok = TRUE;
    for (gchar **p = parts; *p; p++) {
        gint id;
        if (!(*p)[0])
            continue;
        if (n == NVINFER_CFG_MAX_CLASS_IDS || !parse_int(*p, &id) || id < 0) {
            ok = FALSE;
            break;
        }
        ids[n++] = id;
    }
    g_strfreev(parts);
    *count = ok ? n : 0;
    return ok;
}

void nvinfer_cfg_parse_class_ids(NvInferCfg *cfg, const gchar *val)
{
    if (cfg)
        parse_class_ids(val, cfg->operate_on_class_ids, &cfg->n_operate_on_class_ids);
}

void nvinfer_cfg_parse_filter_ids(NvInferCfg *cfg, const gchar *val)
{
    if (cfg)
        parse_class_ids(val, cfg->filter_out_class_ids, &cfg->n_filter_out_class_ids);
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

gboolean nvinfer_cfg_keep_detection(const NvInferCfg *cfg, gint class_id, gfloat confidence,
                                    gfloat width, gfloat height)
{
    if (!cfg || width <= 0.f || height <= 0.f)
        return FALSE;
    const NvInferClassAttrs *a =
        class_id >= 0 && class_id < NVINFER_CFG_MAX_CLASS_IDS ? &cfg->class_attrs[class_id] : NULL;
    gfloat post = a && (a->mask & NVINFER_CLASS_POSTCLUSTER) ? a->postcluster : cfg->postcluster;
    guint min_w = a && (a->mask & NVINFER_CLASS_MIN_W) ? a->min_width : cfg->min_detected_width;
    guint min_h = a && (a->mask & NVINFER_CLASS_MIN_H) ? a->min_height : cfg->min_detected_height;
    guint max_w = a && (a->mask & NVINFER_CLASS_MAX_W) ? a->max_width : cfg->max_detected_width;
    guint max_h = a && (a->mask & NVINFER_CLASS_MAX_H) ? a->max_height : cfg->max_detected_height;
    if (confidence < post || width < (gfloat)min_w || height < (gfloat)min_h ||
        (max_w && width > (gfloat)max_w) || (max_h && height > (gfloat)max_h))
        return FALSE;
    for (guint i = 0; i < cfg->n_filter_out_class_ids; i++)
        if (cfg->filter_out_class_ids[i] == class_id)
            return FALSE;
    return TRUE;
}

gfloat nvinfer_cfg_precluster_for_class(const NvInferCfg *cfg, gint class_id)
{
    if (!cfg)
        return 0.f;
    if (class_id >= 0 && class_id < NVINFER_CFG_MAX_CLASS_IDS) {
        const NvInferClassAttrs *a = &cfg->class_attrs[class_id];
        if (a->mask & NVINFER_CLASS_PRECLUSTER)
            return a->precluster;
    }
    return cfg->precluster;
}

/* These contract names have no nvinfer config-file effect on this AMD backend:
 * group/GObject names that the fork parser warns about, and NVIDIA-only
 * execution or memory controls. Keep this list explicit. Every other known
 * key without an apply_key branch changes inference behavior and must fail. */
static const char *const k_ignored_keys[] = {
    "all",
    "class-attrs-",
    "class-attrs-all",
    "config-file-path",
    "enable-dla",
    "force-implicit-batch-dim",
    "height",
    "model-updated",
    "nvinfer",
    "nvinfer-input-queue-thread",
    "nvinfer-output-thread",
    "primary",
    "property",
    "raw-output-generated-callback",
    "raw-output-generated-userdata",
    "secondary",
    "sink",
    "src",
    "strongly-typed",
    "use-dla-core",
    "w",
    "width",
    "workspace-size",
};

static gboolean apply_class_key(NvInferClassAttrs *a, const char *key, const char *val,
                                gboolean threshold_is_classifier)
{
    guint u = 0;
    gint v = 0;
    gfloat f = 0;
    if (!valid_numeric_value(key, val))
        return FALSE;
    if (strcmp(key, "pre-cluster-threshold") == 0) {
        parse_float(val, &f);
        a->precluster = f;
        a->mask |= NVINFER_CLASS_PRECLUSTER;
    }
    else if (strcmp(key, "post-cluster-threshold") == 0) {
        parse_float(val, &f);
        a->postcluster = f;
        a->mask |= NVINFER_CLASS_POSTCLUSTER;
    }
    else if (strcmp(key, "detected-min-w") == 0) {
        parse_uint(val, &u);
        a->min_width = u;
        a->mask |= NVINFER_CLASS_MIN_W;
    }
    else if (strcmp(key, "detected-min-h") == 0) {
        parse_uint(val, &u);
        a->min_height = u;
        a->mask |= NVINFER_CLASS_MIN_H;
    }
    else if (strcmp(key, "detected-max-w") == 0) {
        parse_uint(val, &u);
        a->max_width = u;
        a->mask |= NVINFER_CLASS_MAX_W;
    }
    else if (strcmp(key, "detected-max-h") == 0) {
        parse_uint(val, &u);
        a->max_height = u;
        a->mask |= NVINFER_CLASS_MAX_H;
    }
    else if (strcmp(key, "roi-top-offset") == 0) {
        parse_uint(val, &u);
        a->roi_top_offset = u;
        a->mask |= NVINFER_CLASS_ROI_TOP;
    }
    else if (strcmp(key, "roi-bottom-offset") == 0) {
        parse_uint(val, &u);
        a->roi_bottom_offset = u;
        a->mask |= NVINFER_CLASS_ROI_BOTTOM;
    }
    else if (strcmp(key, "border-color") == 0) {
        parse_rgba(val, a->border_rgba);
        a->mask |= NVINFER_CLASS_BORDER;
    }
    else if (strcmp(key, "bg-color") == 0) {
        parse_rgba(val, a->bg_rgba);
        a->mask |= NVINFER_CLASS_BG;
    }
    else if (strcmp(key, "nms-iou-threshold") == 0) {
        parse_float(val, &a->nms_iou);
        a->mask |= NVINFER_CLASS_NMS_IOU;
    }
    else if (strcmp(key, "topk") == 0) {
        parse_int(val, &v);
        a->topk = v;
        a->mask |= NVINFER_CLASS_TOPK;
    }
    else if (strcmp(key, "eps") == 0) {
        parse_float(val, &a->eps);
        a->mask |= NVINFER_CLASS_EPS;
    }
    else if (strcmp(key, "dbscan-min-score") == 0) {
        parse_float(val, &a->dbscan_min_score);
        a->mask |= NVINFER_CLASS_DBSCAN_SCORE;
    }
    else if (strcmp(key, "group-threshold") == 0) {
        parse_int(val, &v);
        a->group_threshold = v;
        a->mask |= NVINFER_CLASS_GROUP_THRESHOLD;
    }
    else if (strcmp(key, "threshold") == 0) {
        static int warned;
        parse_float(val, &f);
        a->precluster = f;
        a->mask |= NVINFER_CLASS_PRECLUSTER;
        if (!warned && !threshold_is_classifier) {
            g_warning(
                "nvinfer: class-attrs key 'threshold' is deprecated; use pre-cluster-threshold");
            warned = 1;
        }
    }
    else if (strcmp(key, "minBoxes") == 0) {
        parse_int(val, &v);
        a->min_boxes = v;
        a->mask |= NVINFER_CLASS_MIN_BOXES;
    }
    else {
        return FALSE;
    }
    return TRUE;
}

static gboolean apply_key_value(NvInferCfg *cfg, const char *dir, const char *key, const char *val,
                                gboolean *saw_tlt_key)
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
    else if (strcmp(key, "stabilize-buffer-count") == 0)
        parse_uint(val, &cfg->stabilize_buffer_count);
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
    else if (strcmp(key, "classifier-async-mode") == 0)
        parse_bool(val, &cfg->classifier_async_mode);
    else if (strcmp(key, "secondary-reinfer-interval") == 0)
        parse_uint(val, &cfg->secondary_reinfer_interval);
    else if (strcmp(key, "roi-top-offset") == 0)
        parse_uint(val, &cfg->roi_top_offset);
    else if (strcmp(key, "roi-bottom-offset") == 0)
        parse_uint(val, &cfg->roi_bottom_offset);
    else if (strcmp(key, "clip-object-outside-roi") == 0)
        parse_bool(val, &cfg->clip_object_outside_roi);
    else if (strcmp(key, "crop-objects-to-roi-boundary") == 0)
        parse_bool(val, &cfg->crop_objects_to_roi_boundary);
    else if (strcmp(key, "operate-on-gie-id") == 0 || strcmp(key, "infer-on-gie-id") == 0)
        parse_int(val, &cfg->operate_on_gie_id);
    else if (strcmp(key, "operate-on-class-ids") == 0 || strcmp(key, "infer-on-class-ids") == 0)
        return parse_config_class_ids(val, cfg->operate_on_class_ids, &cfg->n_operate_on_class_ids);
    else if (strcmp(key, "filter-out-class-ids") == 0)
        return parse_config_class_ids(val, cfg->filter_out_class_ids, &cfg->n_filter_out_class_ids);
    else if (strcmp(key, "classifier-threshold") == 0)
        parse_float(val, &cfg->classifier_threshold);
    else if (strcmp(key, "classifier-type") == 0)
        g_strlcpy(cfg->classifier_type, val, sizeof cfg->classifier_type);
    else if (strcmp(key, "output-blob-names") == 0)
        return parse_output_names(cfg, val);
    else if (strcmp(key, "dump-input-tensor") == 0)
        cfg->dump_input_tensor = strcmp(val, "1") == 0;
    else if (strcmp(key, "dump-output-tensor") == 0)
        cfg->dump_output_tensor = strcmp(val, "1") == 0;
    else if (strcmp(key, "overwrite-input-tensor") == 0)
        cfg->overwrite_input_tensor = strcmp(val, "1") == 0;
    else if (strcmp(key, "overwrite-output-tensor") == 0)
        cfg->overwrite_output_tensor = strcmp(val, "1") == 0;
    else if (strcmp(key, "raw-output-file-write") == 0)
        parse_bool(val, &cfg->raw_output_file_write);
    else if (strcmp(key, "ip-tensor-file") == 0)
        resolve_path(cfg->ip_tensor_file, sizeof cfg->ip_tensor_file, dir, val);
    else if (strcmp(key, "op-tensor-files") == 0)
        return parse_output_files(cfg, dir, val);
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
    else if (strcmp(key, "input-tensor-from-meta") == 0 || strcmp(key, "input-tensor-meta") == 0)
        parse_bool(val, &cfg->input_tensor_meta);
    else if (strcmp(key, "maintain-aspect-ratio") == 0)
        parse_bool(val, &cfg->maintain_aspect);
    else if (strcmp(key, "symmetric-padding") == 0)
        parse_bool(val, &cfg->symmetric_padding);
    else if (strcmp(key, "output-tensor-meta") == 0)
        parse_bool(val, &cfg->output_tensor_meta);
    else if (strcmp(key, "output-instance-mask") == 0)
        parse_bool(val, &cfg->output_instance_mask);
    else if (strcmp(key, "auto-inc-mem") == 0)
        parse_bool(val, &cfg->auto_inc_mem);
    else if (strcmp(key, "disable-output-host-copy") == 0)
        parse_bool(val, &cfg->disable_output_host_copy);
    else if (strcmp(key, "warmup-engine") == 0)
        parse_bool(val, &cfg->warmup_engine);
    else if (strcmp(key, "max-gpu-mem-per") == 0)
        parse_float(val, &cfg->max_gpu_mem_per);
    else if (strcmp(key, "tensor-meta-pool-size") == 0)
        parse_uint(val, &cfg->tensor_meta_pool_size);
    else if (strcmp(key, "mean-file") == 0)
        resolve_path(cfg->mean_file, sizeof cfg->mean_file, dir, val);
    else if (strcmp(key, "scaling-compute-hw") == 0) {
        guint hw = 0;
        parse_uint(val, &hw);
        if (hw == 2) {
#ifndef MAINSTREAM_HAVE_VA
            g_warning("nvinfer: scaling-compute-hw=2 (VIC) has no VA scaler in this build");
            return FALSE;
#endif
        }
        cfg->scaling_compute_hw = hw;
    }
    else if (strcmp(key, "scaling-filter") == 0)
        parse_uint(val, &cfg->scaling_filter);
    else if (strcmp(key, "segmentation-output-order") == 0)
        parse_uint(val, &cfg->segmentation_output_order);
    else if (strcmp(key, "segmentation-threshold") == 0)
        parse_float(val, &cfg->segmentation_threshold);
    else if (strcmp(key, "parse-segmentation-func-name") == 0)
        g_strlcpy(cfg->parse_segmentation_func_name, val, sizeof cfg->parse_segmentation_func_name);
    else if (strcmp(key, "minBoxes") == 0) {
        gint v;
        if (!parse_int(val, &v) || v < 0)
            return FALSE;
        cfg->min_boxes = v;
    }
    else if (strcmp(key, "threshold") == 0) {
        static int warned;
        parse_float(val, &cfg->precluster);
        if (!warned && !cfg->class_threshold_is_classifier) {
            g_warning("nvinfer: property key 'threshold' is deprecated; use pre-cluster-threshold");
            warned = 1;
        }
    }
    else if (strcmp(key, "pre-cluster-threshold") == 0)
        parse_float(val, &cfg->precluster);
    else if (strcmp(key, "post-cluster-threshold") == 0)
        parse_float(val, &cfg->postcluster);
    else if (strcmp(key, "detected-min-w") == 0)
        parse_uint(val, &cfg->min_detected_width);
    else if (strcmp(key, "detected-min-h") == 0)
        parse_uint(val, &cfg->min_detected_height);
    else if (strcmp(key, "detected-max-w") == 0)
        parse_uint(val, &cfg->max_detected_width);
    else if (strcmp(key, "detected-max-h") == 0)
        parse_uint(val, &cfg->max_detected_height);
    else if (strcmp(key, "border-color") == 0) {
        parse_rgba(val, cfg->border_rgba);
        cfg->has_border_color = TRUE;
    }
    else if (strcmp(key, "bg-color") == 0) {
        parse_rgba(val, cfg->bg_rgba);
        cfg->has_bg_color = TRUE;
    }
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
    else if (strcmp(key, "parse-classifier-func-name") == 0)
        g_strlcpy(cfg->parse_classifier_func_name, val, sizeof cfg->parse_classifier_func_name);
    else if (strcmp(key, "parse-bbox-instance-mask-func-name") == 0)
        g_strlcpy(cfg->parse_bbox_instance_mask_func_name, val,
                  sizeof cfg->parse_bbox_instance_mask_func_name);
    else if (strcmp(key, "int8-calib-file") == 0)
        resolve_path(cfg->int8_calib_file, sizeof cfg->int8_calib_file, dir, val);
    else if (key_in(key, k_ignored_keys, G_N_ELEMENTS(k_ignored_keys))) {
        g_warning("nvinfer: config key '%s' has no effect on this backend", key);
        return TRUE;
    }
    else if (strcmp(key, "tlt-model-key") == 0) {
        /* Shipped ONNX configs keep this TAO decryption key beside onnx-file.
         * The key is not a model. Reject it only when no portable model is
         * configured; that check happens after the whole file is read. */
        if (saw_tlt_key)
            *saw_tlt_key = TRUE;
        g_warning("nvinfer: config key 'tlt-model-key' ignored: TLT decryption is not implemented");
        return TRUE;
    }
    else if (strcmp(key, "uff-input-blob-name") == 0) {
        /* Savant writes the ONNX input layer name here for every format.
         * It is not a UFF file. The portable engine uses the ONNX graph
         * input, so the name is not stored. uff-file stays rejected. */
        g_warning(
            "nvinfer: config key 'uff-input-blob-name' ignored: the ONNX graph input is used");
        return TRUE;
    }
    else if (strcmp(key, "dynamic-properties") == 0 || strcmp(key, "model-file") == 0 ||
             strcmp(key, "proto-file") == 0 || strcmp(key, "tlt-encoded-model") == 0 ||
             strcmp(key, "uff-file") == 0 || strcmp(key, "uff-input-order") == 0) {
        g_warning("nvinfer: config key '%s' rejected: proprietary Caffe/UFF/TLT/TensorRT loader "
                  "is not implemented",
                  key);
        return FALSE;
    }
    else if (strcmp(key, "custom-network-config") == 0 ||
             strcmp(key, "engine-create-func-name") == 0) {
        g_warning("nvinfer: config key '%s' rejected: TensorRT IBuilder/IRuntime engine-create "
                  "contract has no portable mapping",
                  key);
        return FALSE;
    }
    else if (strcmp(key, "layer-device-precision") == 0) {
        /* Savant writes the default empty list. A non-empty value is still a
         * per-layer TensorRT precision request with no portable mapping. */
        if (val[0] == '\0') {
            g_warning("nvinfer: config key 'layer-device-precision' is empty; ignored");
            return TRUE;
        }
        g_warning("nvinfer: config key '%s' rejected: per-layer TensorRT precision has no "
                  "portable mapping (use network-mode)",
                  key);
        return FALSE;
    }
    else if (strcmp(key, "output-io-formats") == 0) {
        g_warning("nvinfer: config key '%s' rejected: TensorRT tensor IO formats have no "
                  "portable mapping",
                  key);
        return FALSE;
    }
    else {
        g_warning("nvinfer: config key '%s' is recognized but unsupported", key);
        return FALSE;
    }
    return TRUE;
}

/* mainstream change: Savant emits complete parenthesized numeric lists. */
static gboolean apply_key(NvInferCfg *cfg, const char *dir, const char *key, const char *val,
                          gboolean *saw_tlt_key)
{
    if (val && (strcmp(key, "infer-dims") == 0 || strcmp(key, "offsets") == 0 ||
                strcmp(key, "border-color") == 0 || strcmp(key, "bg-color") == 0)) {
        gchar *value = g_strdup(val);
        gchar *inner = g_strstrip(value);
        size_t n = strlen(inner);
        if (n >= 2 && inner[0] == '(' && inner[n - 1] == ')') {
            inner[n - 1] = '\0';
            inner++;
            gboolean ok = apply_key_value(cfg, dir, key, inner, saw_tlt_key);
            g_free(value);
            return ok;
        }
        gboolean ok = apply_key_value(cfg, dir, key, inner, saw_tlt_key);
        g_free(value);
        return ok;
    }
    return apply_key_value(cfg, dir, key, val, saw_tlt_key);
}

gboolean nvinfer_cfg_parse_ini(NvInferCfg *cfg, const gchar *path, GError **err)
{
    GKeyFile *kf;
    gchar *dir;
    gchar **groups;
    gsize ng = 0;
    gboolean ok = TRUE;
    NvInferCfg next;
    gboolean saw_input_tensor_meta = FALSE;

    if (!cfg || !path)
        return FALSE;
    kf = g_key_file_new();
    gboolean yaml = g_str_has_suffix(path, ".yml") || g_str_has_suffix(path, ".yaml");
    if (!(yaml ? nvinfer_cfg_load_yaml(path, kf, err)
               : g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, err))) {
        g_key_file_free(kf);
        return FALSE;
    }
    nvinfer_cfg_init(&next);
    next.class_threshold_is_classifier = cfg->class_threshold_is_classifier;
    gboolean saw_tlt_key = FALSE;
    dir = g_path_get_dirname(path);
    groups = g_key_file_get_groups(kf, &ng);
    for (gsize g = 0; g < ng; g++) {
        const gchar *grp = groups[g];
        gchar **keys;
        gsize nk = 0;
        NvInferClassAttrs *class_attrs = NULL;
        if (!grp)
            continue;
        if (strcmp(grp, "property") != 0 && !g_str_has_prefix(grp, "class-attrs-"))
            continue;
        if (g_str_has_prefix(grp, "class-attrs-") && strcmp(grp, "class-attrs-all") != 0) {
            guint class_id;
            if (!parse_uint(grp + strlen("class-attrs-"), &class_id) ||
                class_id >= NVINFER_CFG_MAX_CLASS_IDS) {
                g_set_error(err, g_quark_from_static_string("nvinfer-config-error"), 1,
                            "Invalid class config group [%s]", grp);
                ok = FALSE;
                break;
            }
            class_attrs = &next.class_attrs[class_id];
        }
        keys = g_key_file_get_keys(kf, grp, &nk, NULL);
        if (!keys)
            continue;
        for (gsize i = 0; i < nk; i++) {
            gchar *val = g_key_file_get_value(kf, grp, keys[i], NULL);
            if (keys[i] && (strcmp(keys[i], "input-tensor-meta") == 0 ||
                            strcmp(keys[i], "input-tensor-from-meta") == 0))
                saw_input_tensor_meta = TRUE;
            if (val) {
                g_strstrip(val);
                if (!(class_attrs ? apply_class_key(class_attrs, keys[i], val,
                                                    cfg->class_threshold_is_classifier)
                                  : apply_key(&next, dir, keys[i], val, &saw_tlt_key))) {
                    g_set_error(err, g_quark_from_static_string("nvinfer-config-error"), 1,
                                "Invalid value or unsupported key for [%s] %s: '%s'", grp, keys[i],
                                val);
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
        else {
            g_set_error(err, g_quark_from_static_string("nvinfer-config-error"), 1,
                        "TensorRT engine-only config is unsupported: %s", e);
            nvinfer_cfg_clear(&next);
            return FALSE;
        }
    }
    if (saw_tlt_key && next.onnx_file[0] == 0) {
        g_set_error(err, g_quark_from_static_string("nvinfer-config-error"), 1,
                    "tlt-model-key without onnx-file: proprietary TLT loader is not implemented");
        nvinfer_cfg_clear(&next);
        return FALSE;
    }
    if ((next.overwrite_input_tensor && !next.ip_tensor_file[0]) ||
        (next.overwrite_output_tensor && !next.n_op_tensor_files)) {
        g_set_error(err, g_quark_from_static_string("nvinfer-config-error"), 1,
                    "Tensor overwrite requires corresponding tensor file paths");
        nvinfer_cfg_clear(&next);
        return FALSE;
    }
    if (next.overwrite_output_tensor && next.n_output_blob_names &&
        next.n_op_tensor_files != next.n_output_blob_names) {
        g_set_error(err, g_quark_from_static_string("nvinfer-config-error"), 1,
                    "op-tensor-files must match output-blob-names count");
        nvinfer_cfg_clear(&next);
        return FALSE;
    }
    load_labels(&next);
    /* deepstream-preprocess-test sets the GObject property and then the config
     * file in one g_object_set. The file omits input-tensor-meta. A missing
     * key must not clear the property; an explicit key still wins. */
    if (!saw_input_tensor_meta)
        next.input_tensor_meta = cfg->input_tensor_meta;
    next.raw_output_cb = cfg->raw_output_cb;
    next.raw_output_cb_ud = cfg->raw_output_cb_ud;
    nvinfer_cfg_clear(cfg);
    *cfg = next;
    return TRUE;
}

gboolean nvinfer_cfg_buffer_stabilized(const NvInferCfg *cfg, guint64 buffer_index)
{
    return cfg && buffer_index > cfg->stabilize_buffer_count;
}

gboolean nvinfer_cfg_select_outputs(const NvInferCfg *cfg, const ProviderTensor *outputs,
                                    int32_t n_outputs, ProviderTensor **selected,
                                    int32_t *n_selected)
{
    if (!cfg || !selected || !n_selected || n_outputs < 0 || (n_outputs && !outputs))
        return FALSE;
    *selected = NULL;
    *n_selected = 0;
    guint wanted = cfg->n_output_blob_names ? cfg->n_output_blob_names : (guint)n_outputs;
    if (!wanted)
        return TRUE;
    ProviderTensor *ordered = g_new0(ProviderTensor, wanted);
    for (guint i = 0; i < wanted; i++) {
        gint index = -1;
        if (cfg->n_output_blob_names) {
            for (gint j = 0; j < n_outputs; j++) {
                if (outputs[j].name && strcmp(outputs[j].name, cfg->output_blob_names[i]) == 0) {
                    index = j;
                    break;
                }
            }
        }
        else
            index = (gint)i;
        if (index < 0) {
            g_free(ordered);
            return FALSE;
        }
        ordered[i] = outputs[index];
    }
    *selected = ordered;
    *n_selected = (int32_t)wanted;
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
