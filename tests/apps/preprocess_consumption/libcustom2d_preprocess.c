/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Open custom preprocess library named by config_preprocess.txt.
 * initLib / CustomAsyncTransformation / CustomTensorPreparation are the
 * symbols the config asks the plugin to call. Normalization is the work:
 * the plugin stages unscaled floats and this library applies
 * pixel-normalization-factor from the config it was given.
 */
#include "custom_preprocess.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>

static float g_norm = 1.f;

static void evidence_line(const char *line)
{
    const char *path = getenv("MAINSTREAM_643_EVIDENCE");
    FILE *out;
    if (!path || !path[0] || !line)
        return;
    out = fopen(path, "a");
    if (!out)
        return;
    if (flock(fileno(out), LOCK_EX) == 0) {
        fputs(line, out);
        fputc('\n', out);
        fflush(out);
        flock(fileno(out), LOCK_UN);
    }
    fclose(out);
}

static float read_norm(const char *path)
{
    FILE *in;
    char line[512];
    float norm = 1.f;
    const char *key = "pixel-normalization-factor=";
    if (!path || !path[0])
        return 0.f;
    in = fopen(path, "r");
    if (!in)
        return 0.f;
    while (fgets(line, sizeof line, in)) {
        char *hit = strstr(line, key);
        if (hit)
            norm = strtof(hit + strlen(key), NULL);
    }
    fclose(in);
    return norm;
}

void *initLib(const char *config_path)
{
    g_norm = read_norm(config_path);
    if (!(g_norm > 0.f))
        return NULL;
    return (void *)1;
}

int CustomAsyncTransformation(const CustomPrepRoi *rois, int nroi, int processing_w,
                              int processing_h)
{
    int i;
    if (!rois || nroi <= 0 || processing_w <= 0 || processing_h <= 0)
        return 1;
    for (i = 0; i < nroi; i++) {
        if (!(rois[i].width > 0.f) || !(rois[i].height > 0.f))
            return 1;
    }
    return 0;
}

int CustomTensorPreparation(void *ctx, float *nchw, int n, int c, int h, int w,
                            const CustomPrepRoi *rois, int nroi)
{
    size_t count, i;
    uint64_t hash;
    char line[256];
    (void)rois;
    (void)nroi;
    if (!ctx || !nchw || n <= 0 || c <= 0 || h <= 0 || w <= 0)
        return 1;
    count = (size_t)n * (size_t)c * (size_t)h * (size_t)w;
    for (i = 0; i < count; i++)
        nchw[i] *= g_norm;
    hash = nvdspreprocess_fnv64(nchw, count * sizeof(float));
    snprintf(line, sizeof line,
             "{\"kind\":\"custom\",\"batch_hash\":\"%016llx\",\"n\":%d,\"c\":%d,\"h\":%d,\"w\":%d}",
             (unsigned long long)hash, n, c, h, w);
    evidence_line(line);
    return 0;
}
