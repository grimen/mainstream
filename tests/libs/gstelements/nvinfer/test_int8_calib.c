/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Portable FP32 calibration corpus reaches
 * migraphx_quantize_int8_options_add_calibration_data, and the quantized
 * model runs. Default mode is the CPU contract (parser + mock compile hook).
 * --amd drives nvinfer_engine_open / provider_program_get on HIP device 0.
 */
#define _POSIX_C_SOURCE 200809L
#include <dlfcn.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include <gst/gst.h>

#include "int8_calib.h"
#include "mgx_api.h"
#include "nvdsmeta.h"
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

static int g_hook_samples;
static unsigned long long g_hook_digest;
static char g_hook_name[64];
static char g_save_path[512];

static int hook_parse(const char *path, int batch, const int64_t *shape, int32_t n_dim,
                      void **out_prog)
{
    (void)path;
    (void)batch;
    (void)shape;
    (void)n_dim;
    *out_prog = calloc(1, 1);
    return *out_prog ? 0 : -1;
}

static int hook_compile_plain(void *prog, ProviderPrecision precision, int offload_copy)
{
    (void)prog;
    (void)precision;
    (void)offload_copy;
    return -1;
}

static int hook_compile_cal(void *prog, ProviderPrecision precision, int offload_copy,
                            const NvInt8Calib *calib)
{
    (void)prog;
    (void)offload_copy;
    if (precision != NV_PROV_INT8 || !calib)
        return -1;
    g_hook_samples = calib->nsamples;
    g_hook_digest = calib->digest;
    snprintf(g_hook_name, sizeof g_hook_name, "%s", calib->name);
    return 0;
}

static int hook_save(void *prog, const char *path)
{
    (void)prog;
    snprintf(g_save_path, sizeof g_save_path, "%s", path ? path : "");
    return 0;
}

static void hook_destroy(void *prog)
{
    free(prog);
}

static void write_corpus(const char *path, float first)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write corpus");
    if (!f)
        return;
    fputs("mainstream-int8-calib 1\nname images\nshape 1 3 8 8\nsamples 2\n", f);
    for (int s = 0; s < 2; s++) {
        for (int i = 0; i < 192; i++) {
            float v = (i == 0 && s == 0) ? first : (float)((i + s) % 7) * 0.05f;
            fprintf(f, "%s%.5f", i ? " " : "", v);
        }
        fputc('\n', f);
    }
    fclose(f);
}

static void test_parser(void)
{
    char dir[] = "/tmp/int8-calib-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char path[256];
    snprintf(path, sizeof path, "%s/good.txt", dir);
    write_corpus(path, 0.25f);
    NvInt8Calib c;
    char err[128];
    CHECK(nv_int8_calib_load(path, &c, err, sizeof err) == 0, "load good corpus");
    CHECK(strcmp(c.name, "images") == 0, "input name");
    CHECK(c.ndim == 4 && c.shape[0] == 1 && c.shape[1] == 3 && c.shape[2] == 8 && c.shape[3] == 8,
          "shape");
    CHECK(c.nsamples == 2 && c.numel == 192 && c.data && c.data[0] == 0.25f, "samples");
    unsigned long long d0 = c.digest;
    nv_int8_calib_free(&c);

    snprintf(path, sizeof path, "%s/other.txt", dir);
    write_corpus(path, 0.75f);
    CHECK(nv_int8_calib_load(path, &c, err, sizeof err) == 0, "load second corpus");
    CHECK(c.digest != d0, "digest changes when samples change");
    nv_int8_calib_free(&c);

    snprintf(path, sizeof path, "%s/bad.txt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write bad");
    if (f) {
        fputs("not-a-corpus\n", f);
        fclose(f);
    }
    CHECK(nv_int8_calib_load(path, &c, err, sizeof err) != 0, "reject non-corpus");
    CHECK(strstr(err, "TensorRT") != NULL, "error names the rejected cache kind");

    snprintf(path, sizeof path, "%s/empty.txt", dir);
    f = fopen(path, "w");
    if (f) {
        fputs("mainstream-int8-calib 1\nname images\nshape 1 3 8 8\nsamples 0\n", f);
        fclose(f);
    }
    CHECK(nv_int8_calib_load(path, &c, err, sizeof err) != 0, "reject empty sample count");
    CHECK(nv_int8_calib_load("/no/such/calib.txt", &c, err, sizeof err) != 0,
          "reject missing file");
}

static void test_hook_and_cache_key(void)
{
    char model[512];
    snprintf(model, sizeof model, "%s/tests/models/tiny_add.onnx", NVINFER_REPO_ROOT);
    FILE *mf = fopen(model, "rb");
    CHECK(mf != NULL, "tiny_add.onnx readable");
    if (mf)
        fclose(mf);

    char dir[] = "/tmp/int8-hook-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp hook");
    char a[256], b[256], cache[256];
    snprintf(a, sizeof a, "%s/a.txt", dir);
    snprintf(b, sizeof b, "%s/b.txt", dir);
    snprintf(cache, sizeof cache, "%s/mxr", dir);
    CHECK(mkdir(cache, 0755) == 0, "mkdir cache");
    write_corpus(a, 0.1f);
    write_corpus(b, 0.9f);

    MgxApi api;
    memset(&api, 0, sizeof api);
    api.parse_onnx = hook_parse;
    api.compile = hook_compile_plain;
    api.compile_calibrated = hook_compile_cal;
    api.save = hook_save;
    api.destroy = hook_destroy;
    mgx_set_api(&api);

    ProviderConfig pc;
    memset(&pc, 0, sizeof pc);
    pc.model_path = model;
    pc.cache_dir = cache;
    pc.precision = NV_PROV_INT8;
    ProviderCtx *ctx = NULL;
    CHECK(provider_create(&pc, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK, "provider_create");
    CHECK(provider_set_int8_calibration(ctx, "/no/such/calib.txt") != NV_PROV_OK,
          "missing corpus fails before compile");
    CHECK(provider_set_int8_calibration(ctx, a) == NV_PROV_OK, "attach corpus");
    int64_t bad[4] = {1, 3, 4, 4};
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, bad, 4, 1, &prog) == NV_PROV_ERR_BAD_ARG,
          "shape mismatch rejected");
    CHECK(strstr(provider_error_string(ctx), "shape") != NULL, "shape error is actionable");
    int64_t shape[4] = {1, 3, 8, 8};
    g_save_path[0] = 0;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK, "calibrated compile hook");
    CHECK(g_hook_samples == 2, "hook saw both samples");
    CHECK(strcmp(g_hook_name, "images") == 0, "hook saw input name");
    char dig[32];
    snprintf(dig, sizeof dig, "%llx", g_hook_digest);
    CHECK(strstr(g_save_path, "int8") != NULL, "cache key stays INT8");
    CHECK(strstr(g_save_path, dig) != NULL, "cache key includes corpus digest");
    char first_path[512];
    snprintf(first_path, sizeof first_path, "%s", g_save_path);
    provider_destroy(ctx);

    ctx = NULL;
    CHECK(provider_create(&pc, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK, "provider_create 2");
    CHECK(provider_set_int8_calibration(ctx, b) == NV_PROV_OK, "attach second corpus");
    g_save_path[0] = 0;
    prog = NULL;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK, "second corpus compiles");
    CHECK(strcmp(g_save_path, first_path) != 0, "different samples invalidate the cache key");
    provider_destroy(ctx);
    mgx_set_api(NULL);
}

static int finite_buf(const float *p, size_t n, float *max_abs)
{
    float m = 0.f;
    if (!p || !n)
        return 0;
    for (size_t i = 0; i < n; i++) {
        if (!isfinite(p[i]))
            return 0;
        float a = fabsf(p[i]);
        if (a > m)
            m = a;
    }
    if (max_abs)
        *max_abs = m;
    return m > 0.f;
}

static int run_provider(const char *model, const char *cache, const char *calib, int int8,
                        const float *input, float *out, size_t out_cap, size_t *out_n)
{
    ProviderConfig pc;
    memset(&pc, 0, sizeof pc);
    pc.model_path = model;
    pc.cache_dir = cache;
    pc.precision = int8 ? NV_PROV_INT8 : NV_PROV_FP32;
    ProviderCtx *ctx = NULL;
    if (provider_create(&pc, NV_PROV_MIGRAPHX, &ctx) != NV_PROV_OK || !ctx)
        return -1;
    if (int8 && provider_set_int8_calibration(ctx, calib) != NV_PROV_OK) {
        fprintf(stderr, "FAIL: set calib: %s\n", provider_error_string(ctx));
        provider_destroy(ctx);
        return -1;
    }
    int64_t shape[4] = {1, 3, 8, 8};
    ProviderProgram *prog = NULL;
    if (provider_program_get(ctx, shape, 4, 1, &prog) != NV_PROV_OK || !prog) {
        fprintf(stderr, "FAIL: program_get: %s\n", provider_error_string(ctx));
        provider_destroy(ctx);
        return -1;
    }
    ProviderTensor in;
    memset(&in, 0, sizeof in);
    in.name = "images";
    in.ptr = input;
    in.shape = shape;
    in.shape_len = 4;
    ProviderTensor *outs = NULL;
    int32_t nout = 0;
    if (provider_run(ctx, prog, &in, 1, &outs, &nout) != NV_PROV_OK || nout < 1 || !outs ||
        !outs[0].ptr) {
        fprintf(stderr, "FAIL: provider_run: %s\n", provider_error_string(ctx));
        provider_destroy(ctx);
        return -1;
    }
    size_t n = 1;
    for (int i = 0; i < outs[0].shape_len; i++)
        n *= (size_t)outs[0].shape[i];
    if (n > out_cap)
        n = out_cap;
    memcpy(out, outs[0].ptr, n * sizeof(float));
    *out_n = n;
    provider_outputs_release(ctx, outs);
    provider_destroy(ctx);
    return 0;
}

static int test_amd(void)
{
    const char *lock_path = getenv("MAINSTREAM_GPU_LOCK");
    int lock_fd = -1;
    if (lock_path && lock_path[0]) {
        lock_fd = open(lock_path, O_CREAT | O_RDWR, 0666);
        if (lock_fd < 0 || flock(lock_fd, LOCK_EX) != 0) {
            fprintf(stderr, "FAIL: could not take GPU lock %s\n", lock_path);
            return 1;
        }
    }
    setenv("HIP_VISIBLE_DEVICES", "0", 1);
    void *h = dlopen("libmigraphx_c.so", RTLD_LAZY | RTLD_LOCAL);
    if (!h)
        h = dlopen("/opt/rocm/lib/libmigraphx_c.so", RTLD_LAZY | RTLD_LOCAL);
    if (!h) {
        printf("SKIP: libmigraphx_c.so not found\n");
        return 0;
    }
    dlclose(h);
    if (access("/dev/kfd", R_OK | W_OK) != 0) {
        printf("SKIP: no AMD GPU (/dev/kfd) for MIGraphX\n");
        return 0;
    }

    char model[512];
    snprintf(model, sizeof model, "%s/tests/models/tiny_conv.onnx", NVINFER_REPO_ROOT);
    if (access(model, R_OK) != 0) {
        fprintf(stderr, "FAIL: tiny_conv.onnx missing at %s\n", model);
        return 1;
    }
    char dir[] = "/tmp/int8-amd-XXXXXX";
    if (!mkdtemp(dir)) {
        fprintf(stderr, "FAIL: mkdtemp\n");
        return 1;
    }
    char calib[256], cache_fp[256], cache_i8[256], cache_nv[256];
    snprintf(calib, sizeof calib, "%s/calib.txt", dir);
    snprintf(cache_fp, sizeof cache_fp, "%s/fp", dir);
    snprintf(cache_i8, sizeof cache_i8, "%s/i8", dir);
    snprintf(cache_nv, sizeof cache_nv, "%s/nv", dir);
    if (mkdir(cache_fp, 0755) || mkdir(cache_i8, 0755) || mkdir(cache_nv, 0755)) {
        fprintf(stderr, "FAIL: cache dirs\n");
        return 1;
    }
    write_corpus(calib, 0.2f);
    if (g_fail)
        return 1;

    float input[192];
    for (int i = 0; i < 192; i++)
        input[i] = (float)((i * 17) % 100) / 100.f;
    float fp[1024], i8[1024];
    size_t nfp = 0, ni8 = 0;
    if (run_provider(model, cache_fp, NULL, 0, input, fp, 1024, &nfp) != 0)
        return 1;
    if (run_provider(model, cache_i8, calib, 1, input, i8, 1024, &ni8) != 0)
        return 1;
    CHECK(nfp == ni8 && nfp > 0, "FP32 and INT8 output lengths match");
    float max_fp = 0.f, max_i8 = 0.f, max_diff = 0.f;
    CHECK(finite_buf(fp, nfp, &max_fp), "FP32 output is finite and non-zero");
    CHECK(finite_buf(i8, ni8, &max_i8), "INT8 output is finite and non-zero");
    for (size_t i = 0; i < nfp && i < ni8; i++) {
        float d = fabsf(fp[i] - i8[i]);
        if (d > max_diff)
            max_diff = d;
    }
    CHECK(mainstream_test_int8_calibration_samples_used() == 2,
          "both calibration samples were applied");
    CHECK(strcmp(provider_compile_target(), "gpu") == 0, "INT8 compiled for the GPU target");
    CHECK(max_diff < 0.5f, "calibrated INT8 stays near FP32");

    if (chdir(dir) != 0) {
        fprintf(stderr, "FAIL: chdir\n");
        return 1;
    }
    setenv("MAINSTREAM_MXR_CACHE", cache_nv, 1);
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    snprintf(cfg.onnx_file, sizeof cfg.onnx_file, "%s", model);
    snprintf(cfg.int8_calib_file, sizeof cfg.int8_calib_file, "%s", calib);
    cfg.network_mode = 1;
    cfg.network_type = 100;
    cfg.infer_c = 3;
    cfg.infer_h = 8;
    cfg.infer_w = 8;
    cfg.batch_size = 1;
    cfg.dump_output_tensor = TRUE;
    NvInferEngine *eng = nvinfer_engine_open(&cfg);
    CHECK(eng && nvinfer_engine_ready(eng), "nvinfer_engine_open with calibration");
    CHECK(eng && strcmp(nvinfer_engine_backend(eng), "migraphx") == 0, "backend is migraphx");
    if (!eng)
        return 1;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 8;
    fm->source_frame_height = 8;
    nvds_add_frame_meta_to_batch(batch, fm);
    nvinfer_engine_bind_tensor(eng, input, 0, 3, 8, 8, 0, 0, 8, 8);
    CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch), "calibrated engine ran a frame");
    FILE *outf = fopen("output_op_tensor.bin", "rb");
    CHECK(outf != NULL, "shipped engine wrote an output tensor");
    float dumped[256];
    size_t got = 0;
    if (outf) {
        got = fread(dumped, sizeof(float), 256, outf);
        fclose(outf);
    }
    float dump_max = 0.f;
    CHECK(got > 0 && finite_buf(dumped, got, &dump_max), "dumped INT8 tensor is non-empty");
    nvinfer_engine_close(eng);
    nvds_destroy_batch_meta(batch);
    unsetenv("MAINSTREAM_MXR_CACHE");
    if (g_fail) {
        fprintf(stderr, "%d INT8 calibration AMD checks failed\n", g_fail);
        return 1;
    }
    printf("INT8_CALIB_RAN samples=%d target=%s max_abs_diff=%.6f out_floats=%zu "
           "nvinfer=migraphx\n",
           mainstream_test_int8_calibration_samples_used(), provider_compile_target(), max_diff,
           got);
    (void)lock_fd;
    return 0;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc > 1 && strcmp(argv[1], "--amd") == 0)
        return test_amd();
    test_parser();
    test_hook_and_cache_key();
    if (g_fail) {
        fprintf(stderr, "%d INT8 calibration contract checks failed\n", g_fail);
        return 1;
    }
    printf("int8_calib_contract: ok\n");
    return 0;
}
