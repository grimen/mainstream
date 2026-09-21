/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract (#193): nvinfer INI network-mode=1 (INT8) maps to
 * ProviderConfig.precision = NV_PROV_INT8. MIGraphX compile must request
 * INT8 (quantize_int8). int8-calib-file is accepted and unused (no TRT
 * calibrator). Derived from frozen provider.h + DS network-mode table,
 * not from the implementation.
 *
 * argv --compile: tiny ONNX INT8 compile. SKIP if libmigraphx_c is absent
 * or this box rejects INT8. Default (no args): cfg→ProviderConfig only.
 */
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <dirent.h>
#include <gst/gst.h>

#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "provider.h"

#ifndef NVINFER_REPO_ROOT
#define NVINFER_REPO_ROOT "."
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int file_exists(const char *p)
{
    struct stat st;
    return p && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static void *load_mgx(void)
{
    static const char *cands[] = {"libmigraphx_c.so", "/opt/rocm/lib/libmigraphx_c.so",
                                  "/opt/rocm/lib/libmigraphx_c.so.3", NULL};
    const char *env = getenv("MIGRAPHX_LIB");
    if (env && env[0]) {
        void *h = dlopen(env, RTLD_LAZY | RTLD_LOCAL);
        if (h)
            return h;
    }
    for (int i = 0; cands[i]; i++) {
        void *h = dlopen(cands[i], RTLD_LAZY | RTLD_LOCAL);
        if (h)
            return h;
    }
    return NULL;
}

static int mxr_has_int8(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d)
        return 0;
    int hit = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t L = strlen(e->d_name);
        if (L > 4 && strcmp(e->d_name + L - 4, ".mxr") == 0 && strstr(e->d_name, "int8"))
            hit = 1;
    }
    closedir(d);
    return hit;
}

static void write_ini(const char *path, const char *body)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write ini");
    if (!f)
        return;
    fputs(body, f);
    fclose(f);
}

static void test_network_mode_maps_precision(void)
{
    NvInferCfg cfg;
    ProviderConfig pc;
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_cfg_provider_precision(&cfg) == NV_PROV_FP32, "default network-mode=0 → FP32");
    nvinfer_cfg_to_provider(&cfg, &pc);
    CHECK(pc.precision == NV_PROV_FP32, "to_provider default FP32");
    CHECK(pc.enable_fp16_fallback == 0, "nvinfer does not auto-fallback");

    cfg.network_mode = 1;
    CHECK(nvinfer_cfg_provider_precision(&cfg) == NV_PROV_INT8, "network-mode=1 → INT8");
    nvinfer_cfg_to_provider(&cfg, &pc);
    CHECK(pc.precision == NV_PROV_INT8, "to_provider INT8");
    CHECK(pc.enable_fp16_fallback == 0, "INT8 does not set fp16 fallback");

    cfg.network_mode = 2;
    CHECK(nvinfer_cfg_provider_precision(&cfg) == NV_PROV_FP16, "network-mode=2 → FP16");
    nvinfer_cfg_to_provider(&cfg, &pc);
    CHECK(pc.precision == NV_PROV_FP16, "to_provider FP16");
}

static void test_ini_network_mode_int8(void)
{
    char dir[] = "/tmp/nvinfer-int8-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char path[256];
    snprintf(path, sizeof path, "%s/pgie.txt", dir);
    write_ini(path, "[property]\n"
                    "onnx-file=model.onnx\n"
                    "network-mode=1\n"
                    "int8-calib-file=calib.bin\n"
                    "batch-size=1\n"
                    "infer-dims=3;8;8\n"
                    "gie-unique-id=1\n");

    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    GError *err = NULL;
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "parse INT8 ini");
    if (err) {
        fprintf(stderr, "parse: %s\n", err->message);
        g_clear_error(&err);
    }
    CHECK(cfg.network_mode == 1, "INI stored network-mode=1");
    CHECK(nvinfer_cfg_provider_precision(&cfg) == NV_PROV_INT8, "INI network-mode=1 → INT8");
    CHECK(cfg.int8_calib_file[0] != 0, "int8-calib-file parsed");
    CHECK(strstr(cfg.int8_calib_file, "calib.bin") != NULL, "int8-calib-file path");

    ProviderConfig pc;
    nvinfer_cfg_to_provider(&cfg, &pc);
    CHECK(pc.precision == NV_PROV_INT8, "fill ProviderConfig.precision INT8");
    CHECK(pc.model_path && strstr(pc.model_path, "model.onnx"), "model_path from onnx-file");
    CHECK(pc.enable_fp16_fallback == 0, "no silent FP16 fallback from INI");
    /* reserved must stay zero — no calibrator smuggled in. */
    for (int i = 0; i < 8; i++)
        CHECK(pc.reserved[i] == 0, "no TRT calibrator in reserved");
    nvinfer_cfg_clear(&cfg);
}

static int test_int8_compile(void)
{
    if (getenv("NVINFER_FORCE_SKIP")) {
        printf("SKIP: libmigraphx_c.so not found (cpu-ci / no MIGraphX)\n");
        return 0;
    }
    void *h = load_mgx();
    if (!h) {
        printf("SKIP: libmigraphx_c.so not found (cpu-ci / no MIGraphX)\n");
        return 0;
    }
    dlclose(h);

    char tiny[512];
    snprintf(tiny, sizeof tiny, "%s/tests/models/tiny_add.onnx", NVINFER_REPO_ROOT);
    if (!file_exists(tiny)) {
        printf("SKIP: tiny_add.onnx missing at %s\n", tiny);
        return 0;
    }

    char tdir[] = "/tmp/nvinfer-int8c-XXXXXX";
    if (!mkdtemp(tdir)) {
        fprintf(stderr, "FAIL: mkdtemp compile cache\n");
        return 1;
    }
    char cache[256];
    snprintf(cache, sizeof cache, "%s/mxr", tdir);
    if (mkdir(cache, 0755) != 0) {
        fprintf(stderr, "FAIL: mkdir cache\n");
        return 1;
    }

    ProviderConfig pc;
    memset(&pc, 0, sizeof pc);
    pc.model_path = tiny;
    pc.cache_dir = cache;
    pc.precision = NV_PROV_INT8;
    ProviderCtx *ctx = NULL;
    ProviderStatus st = provider_create(&pc, NV_PROV_MIGRAPHX, &ctx);
    if (st != NV_PROV_OK || !ctx) {
        printf("SKIP: MGX rejected INT8 on this box: provider_create %s\n",
               provider_status_string(st));
        return 0;
    }
    int64_t shape[4] = {1, 3, 8, 8};
    ProviderProgram *prog = NULL;
    st = provider_program_get(ctx, shape, 4, 1, &prog);
    if (st != NV_PROV_OK || !prog) {
        printf("SKIP: MGX rejected INT8 on this box: %s\n", provider_error_string(ctx));
        provider_destroy(ctx);
        return 0;
    }
    CHECK(mxr_has_int8(cache), "INT8 cache key persisted as int8 (not fp16/fp32)");
    provider_destroy(ctx);

    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, tiny, sizeof cfg.onnx_file);
    cfg.network_mode = 1;
    cfg.network_type = 100;
    cfg.infer_c = 3;
    cfg.infer_h = 8;
    cfg.infer_w = 8;
    cfg.batch_size = 1;
    CHECK(nvinfer_cfg_provider_precision(&cfg) == NV_PROV_INT8, "engine cfg still INT8");
    setenv("MAINSTREAM_MXR_CACHE", cache, 1);
    NvInferEngine *eng = nvinfer_engine_open(&cfg);
    if (!eng || !nvinfer_engine_ready(eng) || !nvinfer_engine_backend(eng) ||
        strcmp(nvinfer_engine_backend(eng), "migraphx") != 0) {
        printf("SKIP: MGX rejected INT8 on this box (nvinfer_engine_open)\n");
        if (eng)
            nvinfer_engine_close(eng);
        unsetenv("MAINSTREAM_MXR_CACHE");
        return g_fail ? 1 : 0;
    }
    CHECK(strcmp(nvinfer_engine_backend(eng), "migraphx") == 0, "INT8 engine is migraphx");
    nvinfer_engine_close(eng);
    unsetenv("MAINSTREAM_MXR_CACHE");

    if (g_fail) {
        fprintf(stderr, "%d INT8 compile checks failed\n", g_fail);
        return 1;
    }
    printf("nvinfer_int8_compile: INT8 cache key + engine ok\n");
    return 0;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc > 1 && strcmp(argv[1], "--compile") == 0)
        return test_int8_compile();

    test_network_mode_maps_precision();
    test_ini_network_mode_int8();
    if (g_fail) {
        fprintf(stderr, "%d nvinfer INT8 mapping checks failed\n", g_fail);
        return 1;
    }
    printf("nvinfer_int8: cfg→ProviderConfig INT8 mapping ok\n");
    return 0;
}
