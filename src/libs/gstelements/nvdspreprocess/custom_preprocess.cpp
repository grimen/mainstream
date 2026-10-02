/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "custom_preprocess.h"

#include <dlfcn.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/file.h>

typedef void *(*InitFn)(const char *);
typedef int (*XformFn)(const CustomPrepRoi *, int, int, int);
typedef int (*PrepFn)(void *, float *, int, int, int, int, const CustomPrepRoi *, int);

static void *g_handle;
static void *g_ctx;
static XformFn g_xform;
static PrepFn g_prep;
static char g_loaded[4096];

static void evidence_line(const char *line)
{
    const char *path = getenv("MAINSTREAM_643_EVIDENCE");
    FILE *f;
    if (!path || !path[0] || !line)
        return;
    f = fopen(path, "a");
    if (!f)
        return;
    if (flock(fileno(f), LOCK_EX) == 0) {
        fputs(line, f);
        fputc('\n', f);
        fflush(f);
        flock(fileno(f), LOCK_UN);
    }
    fclose(f);
}

int nvdspreprocess_custom_prepare(const char *lib_path, const char *config_path, float *host, int n,
                                  int c, int h, int w, const CustomPrepRoi *rois, int nroi)
{
    InitFn init;
    if (!lib_path || !lib_path[0] || !host || n <= 0 || c <= 0 || h <= 0 || w <= 0 || nroi <= 0)
        return 1;
    if (!g_handle || strcmp(g_loaded, lib_path) != 0) {
        if (g_handle)
            dlclose(g_handle);
        g_handle = dlopen(lib_path, RTLD_NOW | RTLD_LOCAL);
        g_ctx = NULL;
        g_xform = NULL;
        g_prep = NULL;
        g_loaded[0] = 0;
        if (!g_handle)
            return 1;
        init = (InitFn)dlsym(g_handle, "initLib");
        g_xform = (XformFn)dlsym(g_handle, "CustomAsyncTransformation");
        g_prep = (PrepFn)dlsym(g_handle, "CustomTensorPreparation");
        if (!init || !g_xform || !g_prep) {
            dlclose(g_handle);
            g_handle = NULL;
            return 1;
        }
        g_ctx = init(config_path ? config_path : "");
        if (!g_ctx) {
            dlclose(g_handle);
            g_handle = NULL;
            return 1;
        }
        snprintf(g_loaded, sizeof g_loaded, "%s", lib_path);
    }
    if (g_xform(rois, nroi, w, h) != 0)
        return 1;
    if (g_prep(g_ctx, host, n, c, h, w, rois, nroi) != 0)
        return 1;
    return 0;
}

void nvdspreprocess_evidence_prepared(int producer_id, const char *targets, const char *tensor_name,
                                      const char *shape, const CustomPrepRoi *roi,
                                      uint64_t slice_hash, uint64_t batch_hash)
{
    char line[1024];
    if (!roi)
        return;
    snprintf(line, sizeof line,
             "{\"kind\":\"prepared\",\"producer_id\":%d,\"targets\":\"%s\",\"tensor_name\":\"%s\","
             "\"shape\":\"%s\",\"source_id\":%d,\"frame_num\":%d,\"pts\":%llu,\"roi\":[%.2f,%.2f,%.2f,%.2f],"
             "\"slice_hash\":\"%016llx\",\"batch_hash\":\"%016llx\"}",
             producer_id, targets ? targets : "", tensor_name ? tensor_name : "", shape ? shape : "",
             roi->source_id, roi->frame_num, (unsigned long long)roi->pts, roi->left, roi->top, roi->width,
             roi->height, (unsigned long long)slice_hash, (unsigned long long)batch_hash);
    evidence_line(line);
}
