/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Text corpus:
 *   mainstream-int8-calib 1
 *   name <input>
 *   shape <d0> <d1> ...
 *   samples <N>
 *   <N lines of numel float32 values>
 * TensorRT calibrator blobs are rejected.
 */
#define _POSIX_C_SOURCE 200809L
#include "int8_calib.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void set_err(char *err, size_t n, const char *msg)
{
    if (err && n)
        snprintf(err, n, "%s", msg ? msg : "");
}

void nv_int8_calib_free(NvInt8Calib *c)
{
    if (!c)
        return;
    free(c->data);
    memset(c, 0, sizeof *c);
}

static unsigned long long fnv1a(const unsigned char *p, size_t n)
{
    unsigned long long h = 1469598103934665603ULL;
    for (size_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static char *next_line(char **cursor)
{
    char *s = *cursor;
    if (!s || !*s)
        return NULL;
    char *nl = strchr(s, '\n');
    if (nl) {
        *nl = 0;
        *cursor = nl + 1;
    }
    else
        *cursor = s + strlen(s);
    if (s[0] && s[strlen(s) - 1] == '\r')
        s[strlen(s) - 1] = 0;
    return s;
}

static int meaningful(const char *s)
{
    while (*s && isspace((unsigned char)*s))
        s++;
    return *s && *s != '#';
}

static const char *skip_ws(const char *s)
{
    while (*s && isspace((unsigned char)*s))
        s++;
    return s;
}

int nv_int8_calib_load(const char *path, NvInt8Calib *out, char *err, size_t err_n)
{
    if (out)
        memset(out, 0, sizeof *out);
    if (!path || !path[0] || !out) {
        set_err(err, err_n, "INT8 calibration path is empty");
        return -1;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        set_err(err, err_n, "INT8 calibration file not found");
        return -1;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        set_err(err, err_n, "INT8 calibration file is unreadable");
        return -1;
    }
    long sz = ftell(f);
    if (sz < 0 || sz > 64L * 1024L * 1024L) {
        fclose(f);
        set_err(err, err_n, "INT8 calibration file is empty or too large");
        return -1;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        set_err(err, err_n, "INT8 calibration file is unreadable");
        return -1;
    }
    char *buf = malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        set_err(err, err_n, "INT8 calibration file is too large to load");
        return -1;
    }
    size_t nread = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    if (nread != (size_t)sz) {
        free(buf);
        set_err(err, err_n, "INT8 calibration file is unreadable");
        return -1;
    }
    buf[sz] = 0;
    unsigned long long digest = fnv1a((const unsigned char *)buf, (size_t)sz);

    char *cursor = buf;
    char *line = NULL;
    while ((line = next_line(&cursor))) {
        if (meaningful(line))
            break;
        line = NULL;
    }
    if (!line || strcmp(skip_ws(line), "mainstream-int8-calib 1") != 0) {
        free(buf);
        set_err(err, err_n,
                "INT8 calibration is not a portable FP32 corpus "
                "(TensorRT calibration caches are not accepted)");
        return -1;
    }

    char name[NV_INT8_CALIB_NAME];
    int64_t shape[NV_INT8_CALIB_MAX_DIM];
    int ndim = 0;
    int nsamples = -1;
    int saw_name = 0, saw_shape = 0;
    memset(name, 0, sizeof name);
    while ((line = next_line(&cursor))) {
        if (!meaningful(line))
            continue;
        const char *s = skip_ws(line);
        if (strncmp(s, "name ", 5) == 0) {
            s = skip_ws(s + 5);
            if (!*s || strlen(s) >= sizeof name) {
                free(buf);
                set_err(err, err_n, "INT8 calibration input name is missing or too long");
                return -1;
            }
            snprintf(name, sizeof name, "%s", s);
            saw_name = 1;
        }
        else if (strncmp(s, "shape ", 6) == 0) {
            s = skip_ws(s + 6);
            ndim = 0;
            while (*s && ndim < NV_INT8_CALIB_MAX_DIM) {
                char *end = NULL;
                long long v = strtoll(s, &end, 10);
                if (end == s || v <= 0) {
                    free(buf);
                    set_err(err, err_n, "INT8 calibration shape is malformed");
                    return -1;
                }
                shape[ndim++] = (int64_t)v;
                s = skip_ws(end);
            }
            if (ndim <= 0 || *s) {
                free(buf);
                set_err(err, err_n, "INT8 calibration shape is malformed");
                return -1;
            }
            saw_shape = 1;
        }
        else if (strncmp(s, "samples ", 8) == 0) {
            char *end = NULL;
            long v = strtol(skip_ws(s + 8), &end, 10);
            if (end == skip_ws(s + 8) || *skip_ws(end) || v <= 0 || v > 64) {
                free(buf);
                set_err(err, err_n, "INT8 calibration sample count is missing or empty");
                return -1;
            }
            nsamples = (int)v;
            break;
        }
        else {
            free(buf);
            set_err(err, err_n, "INT8 calibration header is malformed");
            return -1;
        }
    }
    if (!saw_name || !saw_shape || nsamples <= 0) {
        free(buf);
        set_err(err, err_n, "INT8 calibration corpus is missing name, shape, or samples");
        return -1;
    }
    size_t numel = 1;
    for (int i = 0; i < ndim; i++) {
        if (shape[i] <= 0 || numel > (SIZE_MAX / (size_t)shape[i])) {
            free(buf);
            set_err(err, err_n, "INT8 calibration shape is too large");
            return -1;
        }
        numel *= (size_t)shape[i];
    }
    if (numel == 0 || numel > 4u * 1024u * 1024u) {
        free(buf);
        set_err(err, err_n, "INT8 calibration tensor is empty or too large");
        return -1;
    }
    float *data = calloc((size_t)nsamples * numel, sizeof(float));
    if (!data) {
        free(buf);
        set_err(err, err_n, "INT8 calibration corpus is too large to load");
        return -1;
    }
    for (int s = 0; s < nsamples; s++) {
        do {
            line = next_line(&cursor);
            if (!line) {
                free(data);
                free(buf);
                set_err(err, err_n, "INT8 calibration corpus ended before all samples");
                return -1;
            }
        } while (!meaningful(line));
        const char *p = skip_ws(line);
        for (size_t i = 0; i < numel; i++) {
            char *end = NULL;
            float v = strtof(p, &end);
            if (end == p) {
                free(data);
                free(buf);
                set_err(err, err_n, "INT8 calibration sample is malformed or short");
                return -1;
            }
            data[(size_t)s * numel + i] = v;
            p = skip_ws(end);
        }
        if (*p) {
            free(data);
            free(buf);
            set_err(err, err_n, "INT8 calibration sample has extra values");
            return -1;
        }
    }
    while ((line = next_line(&cursor))) {
        if (meaningful(line)) {
            free(data);
            free(buf);
            set_err(err, err_n, "INT8 calibration corpus has trailing data");
            return -1;
        }
    }
    free(buf);
    snprintf(out->name, sizeof out->name, "%s", name);
    out->ndim = ndim;
    for (int i = 0; i < ndim; i++)
        out->shape[i] = shape[i];
    out->nsamples = nsamples;
    out->numel = numel;
    out->data = data;
    out->digest = digest;
    set_err(err, err_n, "");
    return 0;
}
