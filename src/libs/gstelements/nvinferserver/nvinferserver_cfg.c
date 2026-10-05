/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * YAML / pbtxt subset of nvdsinferserver_plugin.proto PluginControl.
 * Known keys from the frozen protos + packet subset (infer_config, onnx, batch).
 * Unknown keys: warn + continue.
 */
#include "nvinferserver_cfg.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *k_keys[] = {
    "infer_config",
    "input_control",
    "output_control",
    "backend",
    "triton",
    "grpc",
    "preprocess",
    "postprocess",
    "unique_id",
    "gpu_ids",
    "gpu_id",
    "max_batch_size",
    "batch",
    "onnx",
    "onnx_file",
    "process_mode",
    "interval",
    "min_width",
    "min_height",
    "pre_threshold",
    "operate_on_gie_id",
    "operate_on_class_ids",
    "output_tensor_meta",
    "model_name",
    "root",
    "tensor_name",
    "url",
    "dims",
    "name",
    "inputs",
    "scale_factor",
    "labelfile_path",
    "num_detected_classes",
    "detection",
    "classification",
    "segmentation",
    "other",
    "version",
    "normalize",
};

static char *norm_key(const char *k, char *buf, size_t n)
{
    size_t i = 0;
    if (!k)
        return NULL;
    for (; k[0] && i + 1 < n; k++) {
        if (*k == '-')
            buf[i++] = '_';
        else if (*k != ' ' && *k != '\t')
            buf[i++] = (char)tolower((unsigned char)*k);
    }
    buf[i] = 0;
    return buf;
}

static int key_known(const char *k)
{
    char nk[64];
    if (!norm_key(k, nk, sizeof nk))
        return 0;
    for (size_t i = 0; i < G_N_ELEMENTS(k_keys); i++) {
        if (strcmp(nk, k_keys[i]) == 0)
            return 1;
    }
    return 0;
}

static gchar *strip_quotes(gchar *s)
{
    size_t n;
    if (!s)
        return s;
    g_strstrip(s);
    n = strlen(s);
    if (n >= 2 && ((s[0] == '"' && s[n - 1] == '"') || (s[0] == '\'' && s[n - 1] == '\''))) {
        s[n - 1] = 0;
        memmove(s, s + 1, n - 1);
        g_strstrip(s);
    }
    return s;
}

static void resolve_path(char *dst, size_t dstn, const char *dir, const char *val)
{
    if (!val || !val[0]) {
        dst[0] = 0;
        return;
    }
    if (val[0] == '/' || !dir || !dir[0]) {
        g_strlcpy(dst, val, dstn);
        return;
    }
    g_snprintf(dst, dstn, "%s/%s", dir, val);
}

static int parse_uint(const char *s, guint *out)
{
    char *end = NULL;
    unsigned long v;
    if (!s || !out)
        return 0;
    v = strtoul(s, &end, 10);
    if (!end || end == s)
        return 0;
    *out = (guint)v;
    return 1;
}

static int parse_int(const char *s, gint *out)
{
    char *end = NULL;
    long v;
    if (!s || !out)
        return 0;
    v = strtol(s, &end, 10);
    if (!end || end == s)
        return 0;
    *out = (gint)v;
    return 1;
}

static int parse_bool(const char *s, gboolean *out)
{
    if (!s || !out)
        return 0;
    if (!g_ascii_strcasecmp(s, "true") || strcmp(s, "1") == 0) {
        *out = TRUE;
        return 1;
    }
    if (!g_ascii_strcasecmp(s, "false") || strcmp(s, "0") == 0) {
        *out = FALSE;
        return 1;
    }
    return 0;
}

static guint parse_process_mode(const char *s)
{
    char nk[64];
    if (!s)
        return 0;
    if (g_ascii_isdigit((guchar)s[0])) {
        guint v = 0;
        parse_uint(s, &v);
        return v;
    }
    norm_key(s, nk, sizeof nk);
    if (strstr(nk, "full_frame") || strstr(nk, "primary"))
        return NVINFERSERVER_PROCESS_FULL_FRAME;
    if (strstr(nk, "clip_object") || strstr(nk, "secondary"))
        return NVINFERSERVER_PROCESS_OBJECTS;
    return NVINFERSERVER_PROCESS_NONE;
}

void nvinferserver_cfg_parse_class_ids(NvInferServerCfg *cfg, const gchar *val)
{
    gchar **parts;
    if (!cfg)
        return;
    cfg->n_operate_on_class_ids = 0;
    if (!val || !val[0])
        return;
    parts = g_strsplit_set(val, ";,:[] \t", -1);
    for (gchar **p = parts; *p && cfg->n_operate_on_class_ids < NVINFERSERVER_CFG_MAX_CLASS_IDS;
         p++) {
        gint id;
        if (!(*p)[0])
            continue;
        if (parse_int(*p, &id))
            cfg->operate_on_class_ids[cfg->n_operate_on_class_ids++] = id;
    }
    g_strfreev(parts);
}

static void parse_int_list(const char *s, gint *out, guint *n, guint cap)
{
    gchar **parts;
    *n = 0;
    if (!s)
        return;
    parts = g_strsplit_set(s, ";,:[] \t", -1);
    for (gchar **p = parts; *p && *n < cap; p++) {
        gint v;
        if (!(*p)[0])
            continue;
        if (parse_int(*p, &v))
            out[(*n)++] = v;
    }
    g_strfreev(parts);
}

static void apply_key(NvInferServerCfg *cfg, const char *dir, const char *key, const char *val)
{
    char nk[64];
    if (!key_known(key)) {
        if (key && key[0])
            g_warning("nvinferserver: unknown config key '%s'", key);
        return;
    }
    norm_key(key, nk, sizeof nk);
    if (!val)
        val = "";
    if (strcmp(nk, "unique_id") == 0)
        parse_uint(val, &cfg->unique_id);
    else if (strcmp(nk, "gpu_ids") == 0 || strcmp(nk, "gpu_id") == 0) {
        gint ids[8];
        guint n = 0;
        parse_int_list(val, ids, &n, 8);
        if (n > 0 && ids[0] >= 0)
            cfg->gpu_id = (guint)ids[0];
    }
    else if (strcmp(nk, "max_batch_size") == 0 || strcmp(nk, "batch") == 0)
        parse_uint(val, &cfg->batch_size);
    else if (strcmp(nk, "onnx") == 0 || strcmp(nk, "onnx_file") == 0)
        resolve_path(cfg->onnx_file, sizeof cfg->onnx_file, dir, val);
    else if (strcmp(nk, "process_mode") == 0)
        cfg->process_mode = parse_process_mode(val);
    else if (strcmp(nk, "interval") == 0)
        parse_uint(val, &cfg->interval);
    else if (strcmp(nk, "min_width") == 0)
        parse_int(val, &cfg->min_object_width);
    else if (strcmp(nk, "min_height") == 0)
        parse_int(val, &cfg->min_object_height);
    else if (strcmp(nk, "pre_threshold") == 0)
        cfg->pre_threshold = (gfloat)g_ascii_strtod(val, NULL);
    else if (strcmp(nk, "operate_on_gie_id") == 0)
        parse_int(val, &cfg->operate_on_gie_id);
    else if (strcmp(nk, "operate_on_class_ids") == 0)
        nvinferserver_cfg_parse_class_ids(cfg, val);
    else if (strcmp(nk, "output_tensor_meta") == 0)
        parse_bool(val, &cfg->output_tensor_meta);
    else if (strcmp(nk, "labelfile_path") == 0)
        resolve_path(cfg->labelfile_path, sizeof cfg->labelfile_path, dir, val);
    else if (strcmp(nk, "num_detected_classes") == 0)
        parse_uint(val, &cfg->num_detected_classes);
    else if (strcmp(nk, "model_name") == 0)
        g_strlcpy(cfg->triton_model, val, sizeof cfg->triton_model);
    else if (strcmp(nk, "root") == 0)
        resolve_path(cfg->model_repo, sizeof cfg->model_repo, dir, val);
    else if (strcmp(nk, "tensor_name") == 0 && val[0])
        g_strlcpy(cfg->in_name, val, sizeof cfg->in_name);
    else if (strcmp(nk, "url") == 0)
        g_strlcpy(cfg->triton_url, val, sizeof cfg->triton_url);
    else if (strcmp(nk, "name") == 0 && val[0] && !cfg->in_name[0])
        g_strlcpy(cfg->in_name, val, sizeof cfg->in_name);
    else if (strcmp(nk, "dims") == 0) {
        gint d[8];
        guint n = 0;
        parse_int_list(val, d, &n, 8);
        if (n == 3) {
            cfg->infer_c = d[0];
            cfg->infer_h = d[1];
            cfg->infer_w = d[2];
        }
        else if (n >= 4) {
            cfg->infer_c = d[1];
            cfg->infer_h = d[2];
            cfg->infer_w = d[3];
        }
    }
    else if (strcmp(nk, "scale_factor") == 0)
        cfg->net_scale = (gfloat)g_ascii_strtod(val, NULL);
    else if (strcmp(nk, "detection") == 0)
        cfg->network_type = NVINFERSERVER_NET_DETECTOR;
    else if (strcmp(nk, "classification") == 0)
        cfg->network_type = NVINFERSERVER_NET_CLASSIFIER;
    else if (strcmp(nk, "segmentation") == 0)
        cfg->network_type = NVINFERSERVER_NET_SEGMENTATION;
    else if (strcmp(nk, "other") == 0)
        cfg->network_type = NVINFERSERVER_NET_OTHER;
}

static void strip_comment(gchar *line)
{
    int q = 0;
    for (gchar *p = line; *p; p++) {
        if (*p == '"' || *p == '\'')
            q = !q;
        else if (!q && (*p == '#' || (*p == '/' && p[1] == '/'))) {
            *p = 0;
            break;
        }
    }
}

void nvinferserver_cfg_init(NvInferServerCfg *cfg)
{
    if (!cfg)
        return;
    memset(cfg, 0, sizeof *cfg);
    cfg->operate_on_gie_id = -1;
    cfg->network_type = NVINFERSERVER_NET_OTHER;
    cfg->net_scale = 1.f;
}

void nvinferserver_cfg_clear(NvInferServerCfg *cfg)
{
    if (!cfg)
        return;
    memset(cfg, 0, sizeof *cfg);
    cfg->operate_on_gie_id = -1;
    cfg->network_type = NVINFERSERVER_NET_OTHER;
    cfg->net_scale = 1.f;
}

static int key_boundary(const char *line, const char *at)
{
    if (at == line)
        return 1;
    char c = at[-1];
    return !g_ascii_isalnum((guchar)c) && c != '_';
}

static void parse_line_kvs(NvInferServerCfg *cfg, const char *dir, const char *line)
{
    size_t i;
    for (i = 0; i < G_N_ELEMENTS(k_keys); i++) {
        const char *k = k_keys[i];
        size_t klen = strlen(k);
        const char *p = line;
        while ((p = strstr(p, k))) {
            const char *after;
            gchar val[512];
            size_t vl;
            if (!key_boundary(line, p)) {
                p += klen;
                continue;
            }
            after = p + klen;
            while (*after == ' ' || *after == '\t')
                after++;
            if (*after != ':') {
                /* Presence keys: `detection {`. Do not treat `model.onnx` as
                 * key `onnx` at end-of-token. */
                if (*after == '{')
                    apply_key(cfg, dir, k, "");
                p += klen;
                continue;
            }
            after++;
            g_strlcpy(val, after, sizeof val);
            g_strstrip(val);
            strip_quotes(val);
            vl = strlen(val);
            while (vl && (val[vl - 1] == '}' || val[vl - 1] == '{' || val[vl - 1] == ',')) {
                val[--vl] = 0;
                g_strstrip(val);
                strip_quotes(val);
                vl = strlen(val);
            }
            apply_key(cfg, dir, k, val);
            p += klen;
        }
    }
}

/* mainstream change (#462): model_repo/<model>/config.pbtxt names the plan
 * file. The bytes at model_repo/<model>/1/<default_model_filename> are ONNX
 * even when the filename ends in .engine. */
static void resolve_model_repo(NvInferServerCfg *cfg)
{
    gchar *pbtxt_path = NULL;
    gchar *text = NULL;
    gsize n = 0;
    gchar **lines = NULL;
    char filename[256];
    int seen_input = 0;
    int want_dims = 0;
    int nd = 0;
    int dims[3] = {0, 0, 0};
    filename[0] = 0;
    if (!cfg || cfg->onnx_file[0] || !cfg->model_repo[0] || !cfg->triton_model[0])
        return;
    pbtxt_path = g_strdup_printf("%s/%s/config.pbtxt", cfg->model_repo, cfg->triton_model);
    if (!g_file_get_contents(pbtxt_path, &text, &n, NULL) || !text) {
        g_warning("nvinferserver: model repository config is absent: %s", pbtxt_path);
        g_free(pbtxt_path);
        return;
    }
    lines = g_strsplit(text, "\n", -1);
    g_free(text);
    for (gchar **lp = lines; lp && *lp; lp++) {
        gchar *line = *lp;
        gchar *q1;
        gchar *q2;
        strip_comment(line);
        g_strstrip(line);
        if (!filename[0] && g_str_has_prefix(line, "default_model_filename")) {
            q1 = strchr(line, '"');
            q2 = q1 ? strchr(q1 + 1, '"') : NULL;
            if (q1 && q2 && (size_t)(q2 - q1) < sizeof filename) {
                memcpy(filename, q1 + 1, (size_t)(q2 - q1 - 1));
                filename[q2 - q1 - 1] = 0;
            }
        }
        if (!seen_input && (strstr(line, "input [") || strstr(line, "input[")))
            seen_input = 1;
        if (seen_input && !cfg->in_name[0] && g_str_has_prefix(line, "name")) {
            q1 = strchr(line, '"');
            q2 = q1 ? strchr(q1 + 1, '"') : NULL;
            if (q1 && q2 && (size_t)(q2 - q1 - 1) < sizeof cfg->in_name) {
                memcpy(cfg->in_name, q1 + 1, (size_t)(q2 - q1 - 1));
                cfg->in_name[q2 - q1 - 1] = 0;
            }
        }
        if (seen_input && cfg->infer_h <= 0 && strstr(line, "dims"))
            want_dims = 1;
        if (want_dims && nd < 3) {
            char *p = line;
            while (*p && nd < 3) {
                char *end = NULL;
                long v;
                while (*p && (*p < '0' || *p > '9') && *p != '-')
                    p++;
                if (!*p)
                    break;
                v = strtol(p, &end, 10);
                if (end == p)
                    break;
                dims[nd++] = (int)v;
                p = end;
            }
        }
        if (nd == 3)
            want_dims = 0;
    }
    g_strfreev(lines);
    if (!filename[0]) {
        g_warning("nvinferserver: %s has no default_model_filename", pbtxt_path);
        g_free(pbtxt_path);
        return;
    }
    g_snprintf(cfg->onnx_file, sizeof cfg->onnx_file, "%s/%s/1/%s", cfg->model_repo,
               cfg->triton_model, filename);
    if (cfg->infer_h <= 0 && nd == 3) {
        cfg->infer_c = dims[0];
        cfg->infer_h = dims[1];
        cfg->infer_w = dims[2];
    }
    g_free(pbtxt_path);
}

gboolean nvinferserver_cfg_parse(NvInferServerCfg *cfg, const gchar *path, GError **err)
{
    gchar *text = NULL;
    gsize n = 0;
    gchar *dir;
    gchar **lines;

    if (!cfg || !path) {
        g_set_error(err, G_FILE_ERROR, G_FILE_ERROR_INVAL, "missing cfg/path");
        return FALSE;
    }
    if (!g_file_get_contents(path, &text, &n, err) || !text)
        return FALSE;
    dir = g_path_get_dirname(path);
    lines = g_strsplit(text, "\n", -1);
    g_free(text);
    for (gchar **lp = lines; *lp; lp++) {
        gchar *line = *lp;
        strip_comment(line);
        g_strstrip(line);
        if (!line[0])
            continue;
        parse_line_kvs(cfg, dir, line);
    }
    g_strfreev(lines);
    resolve_model_repo(cfg);
    g_free(dir);
    return TRUE;
}
