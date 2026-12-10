/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * The provider's production MIGraphX binding (no mgx_set_api) against a CPU
 * stand-in for libmigraphx_c (fake_migraphx_c.c), loaded through the documented
 * MIGRAPHX_LIB switch. The stand-in follows the public MIGraphX C API
 * (docs/research/inference/migraphx.h); this test asserts provider.h / int8_calib.h /
 * mgx_api.h behaviour and the MIGraphX calls those contracts require:
 *
 *   - provider_program_get compiles for the requested input shape and batch
 *     (pad-to-fixed compiles the fixed batch); FP16 => quantize_fp16;
 *     INT8 => quantize_int8, never a silent FP32 compile; a calibration corpus is
 *     fed sample by sample to add_calibration_data (mgx_api.h)
 *   - provider_compile_target(): "gpu" or "ref" after a successful compile, ""
 *     otherwise (docs/research/ABI-MIGRATIONS.md)
 *   - compiled programs persist to and load from cache_dir; a save failure is
 *     NV_PROV_ERR_CACHE
 *   - provider_run binds inputs by name, rejects tensors that do not match the
 *     compiled program, returns typed output views valid until the next run or
 *     release, and maps backend failures to NV_PROV_ERR_RUN
 *   - every MIGraphX handle the provider creates is destroyed (ownership)
 *
 * The HIP runtime is hidden from this process (dlopen of libamdhip64 fails), the
 * state of a host without ROCm's HIP library. Paths that need HIP memory report an
 * error here and are exercised on GPU hosts by test_buffers.c.
 *
 * Modes (argv[1]), each a separate process because the binding is process-wide:
 *   full     stand-in exporting the full API
 *   minimal  without the optional compile-mode, input-shape and shape_create symbols
 *   noint8   without the optional quantize_int8 symbols
 *   nosave   without the required migraphx_save symbol
 *   absent   no MIGraphX library at all
 */
#define _POSIX_C_SOURCE 200809L
#include "fake_migraphx_c.h"
#include "int8_calib.h"
#include "mgx_api.h"
#include "provider.h"

#include <ctype.h>
#include <dirent.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef A4_REPO_ROOT
#define A4_REPO_ROOT "."
#endif

static int g_hide_system_mgx;
void *__real_dlopen(const char *path, int flags);
void *__wrap_dlopen(const char *path, int flags)
{
    if (path && strstr(path, "libamdhip64"))
        return NULL;
    if (path && g_hide_system_mgx && strstr(path, "libmigraphx_c"))
        return NULL;
    return __real_dlopen(path, flags);
}

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (m));                          \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static FakeMgxCtl *C;
static char g_dir[64];
static char g_model[256];

static int contains_ci(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; hay && *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] &&
               tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i]))
            i++;
        if (i == n)
            return 1;
    }
    return 0;
}

static void no_live_handles(const char *where)
{
    long live = C->live_programs + C->live_onnx_options + C->live_compile_options +
                C->live_targets + C->live_file_options + C->live_int8_options + C->live_shapes +
                C->live_arguments + C->live_parameters + C->live_parameter_shapes + C->live_results;
    CHECK(live == 0, where);
    if (live)
        fprintf(stderr,
                "  live: prog=%ld onnx=%ld copts=%ld tgt=%ld fopts=%ld i8=%ld shp=%ld arg=%ld "
                "par=%ld pshp=%ld res=%ld\n",
                C->live_programs, C->live_onnx_options, C->live_compile_options, C->live_targets,
                C->live_file_options, C->live_int8_options, C->live_shapes, C->live_arguments,
                C->live_parameters, C->live_parameter_shapes, C->live_results);
}

/* Fresh stand-in state with one float32 input "name" of the given dims. */
static void model1(const char *name, size_t d0, size_t d1, size_t d2, size_t d3)
{
    no_live_handles("previous case released every MIGraphX handle");
    memset(C, 0, sizeof *C);
    C->n_params = 1;
    snprintf(C->param_names[0], sizeof C->param_names[0], "%s", name);
    C->param_rank[0] = 4;
    C->param_dims[0][0] = d0;
    C->param_dims[0][1] = d1;
    C->param_dims[0][2] = d2;
    C->param_dims[0][3] = d3;
}

static void add_param(const char *name, int type)
{
    int i = C->n_params++;
    snprintf(C->param_names[i], sizeof C->param_names[i], "%s", name);
    C->param_rank[i] = C->param_rank[0];
    memcpy(C->param_dims[i], C->param_dims[0], sizeof C->param_dims[i]);
    C->param_type[i] = type;
}

static ProviderConfig cfg_for(ProviderPrecision precision, const char *cache)
{
    ProviderConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.model_path = g_model;
    cfg.cache_dir = cache;
    cfg.precision = precision;
    return cfg;
}

static ProviderCtx *make_ctx(const ProviderConfig *cfg)
{
    ProviderCtx *ctx = NULL;
    CHECK(provider_create(cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK && ctx, "provider_create");
    return ctx;
}

static const int64_t k_shape[4] = {1, 3, 2, 2};

/* Compile status of a fresh context for k_shape at batch 1. */
static ProviderStatus get_status(const ProviderConfig *cfg, ProviderCtx **keep)
{
    ProviderCtx *ctx = make_ctx(cfg);
    ProviderProgram *prog = NULL;
    ProviderStatus st = provider_program_get(ctx, k_shape, 4, 1, &prog);
    if (keep)
        *keep = ctx;
    else
        provider_destroy(ctx);
    return st;
}

static ProviderTensor host_tensor(const char *name, const float *data, const int64_t *shape)
{
    ProviderTensor t = {.name = name, .ptr = data, .shape = shape, .shape_len = 4};
    return t;
}

static int count_mxr(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d)
        return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t len = strlen(e->d_name);
        if (len > 4 && strcmp(e->d_name + len - 4, ".mxr") == 0)
            n++;
    }
    closedir(d);
    return n;
}

static int copy_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    FILE *out = fopen(dst, "wb");
    int rc = in && out ? 0 : -1;
    char buf[4096];
    size_t n;
    while (rc == 0 && (n = fread(buf, 1, sizeof buf, in)) != 0)
        if (fwrite(buf, 1, n, out) != n)
            rc = -1;
    if (in)
        fclose(in);
    if (out && fclose(out) != 0)
        rc = -1;
    return rc;
}

/* ---- compile ---------------------------------------------------------------------- */
static void test_compile_shapes_and_precision(void)
{
    ProviderConfig fp32 = cfg_for(NV_PROV_FP32, NULL);

    /* The requested input shape is the compiled one; host programs use offload_copy. */
    model1("A", 0, 3, 0, 0);
    CHECK(get_status(&fp32, NULL) == NV_PROV_OK, "FP32 compile");
    CHECK(C->compiled_rank == 4 && C->compiled_dims[0] == 1 && C->compiled_dims[1] == 3 &&
              C->compiled_dims[2] == 2 && C->compiled_dims[3] == 2,
          "program compiled for the requested input shape");
    CHECK(C->offload_copy == 1, "host program compiled with offload_copy");
    CHECK(C->fp16_calls == 0 && C->int8_calls == 0, "FP32 is not quantized");
    CHECK(strcmp(C->last_target, "gpu") == 0, "GPU target preferred");
    CHECK(strcmp(provider_compile_target(), "gpu") == 0, "compile target reports gpu");

    /* Pad-to-fixed compiles the fixed batch, whatever the requested view's batch. */
    model1("A", 0, 3, 0, 0);
    ProviderConfig fixed = fp32;
    fixed.batch_mode = 1;
    fixed.batch_fixed = 4;
    CHECK(get_status(&fixed, NULL) == NV_PROV_OK, "fixed-batch compile");
    CHECK(C->compiled_dims[0] == 4, "pad-to-fixed compiles batch_fixed");

    /* A dynamic batch dimension resolves to the requested batch. */
    model1("x", 0, 3, 2, 2);
    ProviderCtx *ctx = make_ctx(&fp32);
    ProviderProgram *prog = NULL;
    int64_t b2[4] = {2, 3, 2, 2};
    CHECK(provider_program_get(ctx, b2, 4, 2, &prog) == NV_PROV_OK, "batch-2 compile");
    CHECK(C->compiled_dims[0] == 2, "dynamic batch compiled at the requested batch");
    float data[24];
    for (int i = 0; i < 24; i++)
        data[i] = (float)i;
    ProviderTensor in = host_tensor("x", data, b2);
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "batch-2 run");
    CHECK(n_out == 1 && out[0].shape_len == 4 && out[0].shape[0] == 2,
          "batch-2 output keeps the batch");
    provider_destroy(ctx);

    model1("A", 0, 3, 0, 0);
    ProviderConfig fp16 = cfg_for(NV_PROV_FP16, NULL);
    CHECK(get_status(&fp16, NULL) == NV_PROV_OK, "FP16 compile");
    CHECK(C->fp16_calls == 1 && C->int8_calls == 0, "FP16 applies quantize_fp16");

    model1("A", 0, 3, 0, 0);
    ProviderConfig int8 = cfg_for(NV_PROV_INT8, NULL);
    CHECK(get_status(&int8, NULL) == NV_PROV_OK, "INT8 compile");
    CHECK(C->int8_calls == 1 && C->fp16_calls == 0, "INT8 applies quantize_int8");
    no_live_handles("compile cases released every handle");
}

static void test_compile_failures(void)
{
    ProviderConfig fp32 = cfg_for(NV_PROV_FP32, NULL);
    ProviderCtx *ctx = NULL;

    model1("A", 1, 3, 2, 2);
    C->fail_onnx_options = 1;
    CHECK(get_status(&fp32, NULL) == NV_PROV_ERR_MODEL, "onnx options failure is a model error");
    model1("A", 1, 3, 2, 2);
    C->fail_parse = 1;
    CHECK(get_status(&fp32, &ctx) == NV_PROV_ERR_MODEL, "parse failure is NV_PROV_ERR_MODEL");
    CHECK(contains_ci(provider_error_string(ctx), "parse"), "parse failure explained");
    provider_destroy(ctx);

    model1("A", 1, 3, 2, 2);
    C->fail_fp16 = 1;
    ProviderConfig fp16 = cfg_for(NV_PROV_FP16, NULL);
    CHECK(get_status(&fp16, &ctx) == NV_PROV_ERR_COMPILE, "quantize_fp16 failure");
    CHECK(contains_ci(provider_error_string(ctx), "fp16"), "fp16 failure explained");
    provider_destroy(ctx);

    model1("A", 1, 3, 2, 2);
    C->fail_compile_options = 1;
    CHECK(get_status(&fp32, NULL) == NV_PROV_ERR_COMPILE, "compile options failure");

    /* GPU target unavailable: the reference target compiles, and is reported. */
    model1("A", 1, 3, 2, 2);
    C->fail_gpu_target = 1;
    CHECK(get_status(&fp32, NULL) == NV_PROV_OK, "ref target used when gpu target is absent");
    CHECK(strcmp(C->last_target, "ref") == 0, "compiled on ref");
    CHECK(strcmp(provider_compile_target(), "ref") == 0, "compile target reports ref");

    model1("A", 1, 3, 2, 2);
    C->fail_gpu_target = C->fail_ref_target = 1;
    CHECK(get_status(&fp32, &ctx) == NV_PROV_ERR_COMPILE, "no target at all");
    CHECK(provider_error_string(ctx)[0] != 0, "missing target explained");
    provider_destroy(ctx);

    /* GPU compile failure: a host with a GPU device fails unless the reference
     * fallback is allowed; a host without one falls back to ref. */
    int has_gpu_device = access("/dev/kfd", F_OK) == 0;
    model1("A", 1, 3, 2, 2);
    C->fail_gpu_compile = 1;
    ProviderStatus st = get_status(&fp32, NULL);
    if (has_gpu_device) {
        CHECK(st == NV_PROV_ERR_COMPILE, "GPU host: failed gpu compile is an error");
        CHECK(strcmp(provider_compile_target(), "") == 0, "no target after a failed compile");
    }
    else {
        CHECK(st == NV_PROV_OK, "no GPU device: failed gpu compile falls back to ref");
        CHECK(strcmp(provider_compile_target(), "ref") == 0, "fallback reported as ref");
    }
    setenv("MAINSTREAM_MIGRAPHX_ALLOW_REF", "1", 1);
    model1("A", 1, 3, 2, 2);
    C->fail_gpu_compile = 1;
    CHECK(get_status(&fp32, NULL) == NV_PROV_OK, "ALLOW_REF: failed gpu compile uses ref");
    CHECK(strcmp(C->last_target, "ref") == 0 && strcmp(provider_compile_target(), "ref") == 0,
          "ALLOW_REF fallback reported as ref");

    model1("A", 1, 3, 2, 2);
    C->fail_gpu_compile = C->fail_ref_compile = 1;
    CHECK(get_status(&fp32, &ctx) == NV_PROV_ERR_COMPILE, "both targets fail to compile");
    CHECK(contains_ci(provider_error_string(ctx), "compile"), "compile failure explained");
    CHECK(strcmp(provider_compile_target(), "") == 0, "no target after a failed compile");
    provider_destroy(ctx);

    model1("A", 1, 3, 2, 2);
    C->fail_gpu_compile = C->fail_ref_target = 1;
    CHECK(get_status(&fp32, NULL) == NV_PROV_ERR_COMPILE, "gpu compile fails, ref unavailable");

    /* INT8 is never silently compiled as another precision. */
    ProviderConfig int8 = cfg_for(NV_PROV_INT8, NULL);
    model1("A", 1, 3, 2, 2);
    C->fail_gpu_compile = C->fail_ref_compile = 1;
    CHECK(get_status(&int8, &ctx) == NV_PROV_ERR_COMPILE, "INT8 compile failure");
    CHECK(contains_ci(provider_error_string(ctx), "int8"), "INT8 compile failure names INT8");
    provider_destroy(ctx);
    unsetenv("MAINSTREAM_MIGRAPHX_ALLOW_REF");

    model1("A", 1, 3, 2, 2);
    C->fail_int8_options = 1;
    CHECK(get_status(&int8, NULL) == NV_PROV_ERR_COMPILE, "INT8 options failure");
    model1("A", 1, 3, 2, 2);
    C->fail_quantize_int8 = 1;
    CHECK(get_status(&int8, &ctx) == NV_PROV_ERR_COMPILE, "quantize_int8 failure");
    CHECK(contains_ci(provider_error_string(ctx), "int8"), "quantize failure names INT8");
    CHECK(C->compile_calls == 0, "no compile after a failed INT8 quantization");
    provider_destroy(ctx);

    /* enable_fp16_fallback downgrades a failed INT8 compile to FP16. */
    model1("A", 1, 3, 2, 2);
    C->fail_quantize_int8 = 1;
    ProviderConfig fb = int8;
    fb.enable_fp16_fallback = 1;
    CHECK(get_status(&fb, NULL) == NV_PROV_OK, "INT8 failure falls back to FP16");
    CHECK(C->fp16_calls == 1, "fallback program quantized to FP16");
    no_live_handles("compile failures released every handle");
}

/* ---- INT8 calibration ------------------------------------------------------------- */
static char g_corpus[300];

static void write_corpus(const char *name, int samples)
{
    FILE *f = fopen(g_corpus, "w");
    CHECK(f != NULL, "open corpus");
    if (!f)
        return;
    fprintf(f, "mainstream-int8-calib 1\nname %s\nshape 1 3 2 2\nsamples %d\n", name, samples);
    for (int s = 0; s < samples; s++) {
        for (int i = 0; i < 12; i++)
            fprintf(f, "%s%g", i ? " " : "", (double)s + 0.25 + (double)i);
        fputc('\n', f);
    }
    fclose(f);
}

static ProviderStatus calibrated_get(ProviderCtx **keep)
{
    ProviderConfig int8 = cfg_for(NV_PROV_INT8, NULL);
    ProviderCtx *ctx = make_ctx(&int8);
    CHECK(provider_set_int8_calibration(ctx, g_corpus) == NV_PROV_OK, "attach corpus");
    ProviderProgram *prog = NULL;
    ProviderStatus st = provider_program_get(ctx, k_shape, 4, 1, &prog);
    if (keep)
        *keep = ctx;
    else
        provider_destroy(ctx);
    return st;
}

static void test_calibration(void)
{
    snprintf(g_corpus, sizeof g_corpus, "%s/calib.txt", g_dir);
    write_corpus("A", 3);

    model1("A", 1, 3, 2, 2);
    ProviderCtx *ctx = NULL;
    CHECK(calibrated_get(&ctx) == NV_PROV_OK, "calibrated INT8 compile");
    CHECK(C->int8_calls == 1, "quantize_int8 applied once");
    CHECK(C->calib_samples == 3, "every sample passed to add_calibration_data");
    CHECK(strcmp(C->calib_names[0], "A") == 0 && strcmp(C->calib_names[2], "A") == 0,
          "samples bound to the corpus input name");
    CHECK(C->calib_first[0] == 0.25f && C->calib_first[1] == 1.25f && C->calib_first[2] == 2.25f,
          "samples passed in corpus order with their values");
    CHECK(provider_int8_calibration_samples_used() == 3, "samples_used reports the corpus");
    CHECK(C->live_shapes == 0 && C->live_arguments == 0 && C->live_parameters == 0 &&
              C->live_int8_options == 0,
          "calibration handles released after the compile");
    provider_destroy(ctx);

    /* Any failure while feeding samples is a compile error and leaks nothing. */
    struct {
        const char *what;
        int *flag;
        int value;
    } cases[] = {
        {"first shape_create", &C->fail_shape_create, 1},
        {"second shape_create", &C->fail_shape_create_at, 2},
        {"first argument_create", &C->fail_argument_create, 1},
        {"second argument_create", &C->fail_argument_create_at, 2},
        {"parameters_create", &C->fail_params_create, 1},
        {"parameters_add", &C->fail_params_add, 1},
        {"add_calibration_data", &C->fail_add_calibration, 1},
        {"quantize_int8", &C->fail_quantize_int8, 1},
        {"options_create", &C->fail_int8_options, 1},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        model1("A", 1, 3, 2, 2);
        *cases[i].flag = cases[i].value;
        CHECK(calibrated_get(&ctx) == NV_PROV_ERR_COMPILE, cases[i].what);
        CHECK(provider_error_string(ctx)[0] != 0, "calibration failure explained");
        CHECK(C->compile_calls == 0, "no uncalibrated compile after a calibration failure");
        provider_destroy(ctx);
        no_live_handles(cases[i].what);
    }

    setenv("MAINSTREAM_MIGRAPHX_ALLOW_REF", "1", 1);
    model1("A", 1, 3, 2, 2);
    C->fail_gpu_compile = C->fail_ref_compile = 1;
    CHECK(calibrated_get(&ctx) == NV_PROV_ERR_COMPILE, "calibrated compile failure");
    CHECK(contains_ci(provider_error_string(ctx), "int8"), "calibrated failure names INT8");
    provider_destroy(ctx);
    unsetenv("MAINSTREAM_MIGRAPHX_ALLOW_REF");
    no_live_handles("calibration released every handle");
}

/* ---- cache ------------------------------------------------------------------------- */
static void test_cache(void)
{
    char cache[300];
    snprintf(cache, sizeof cache, "%s/cache", g_dir);
    ProviderConfig cfg = cfg_for(NV_PROV_FP32, cache);
    model1("A", 1, 3, 2, 2);
    CHECK(get_status(&cfg, NULL) == NV_PROV_OK, "compile and persist");
    CHECK(C->save_calls == 1 && count_mxr(cache) == 1, "compiled program persisted as .mxr");

    /* A new context loads the persisted program instead of compiling, and runs it. */
    int parses = C->parse_calls;
    ProviderCtx *ctx = make_ctx(&cfg);
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, k_shape, 4, 1, &prog) == NV_PROV_OK, "cache hit");
    CHECK(C->load_calls == 1 && C->parse_calls == parses, "cache hit loads, never parses");
    float data[12];
    for (int i = 0; i < 12; i++)
        data[i] = 7.0f + (float)i;
    ProviderTensor in = host_tensor("A", data, k_shape);
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "loaded program runs");
    CHECK(n_out == 1 && out[0].ptr && ((const float *)out[0].ptr)[11] == 18.0f,
          "loaded program output");
    provider_destroy(ctx);

    /* An unloadable cache entry is recompiled. */
    C->fail_load = 1;
    parses = C->parse_calls;
    CHECK(get_status(&cfg, NULL) == NV_PROV_OK, "unloadable cache entry recompiled");
    CHECK(C->parse_calls == parses + 1, "recompiled from the model");
    C->fail_load = 0;

    C->fail_file_options = 1;
    parses = C->parse_calls;
    CHECK(get_status(&cfg, NULL) == NV_PROV_ERR_CACHE, "file options failure on save");
    CHECK(C->parse_calls == parses + 1, "load without file options falls back to compile");
    C->fail_file_options = 0;

    char other[300];
    snprintf(other, sizeof other, "%s/cache-save", g_dir);
    ProviderConfig cfg2 = cfg_for(NV_PROV_FP32, other);
    C->fail_save = 1;
    ProviderCtx *failed = NULL;
    CHECK(get_status(&cfg2, &failed) == NV_PROV_ERR_CACHE, "save failure is NV_PROV_ERR_CACHE");
    CHECK(contains_ci(provider_error_string(failed), "save"), "save failure explained");
    provider_destroy(failed);
    CHECK(count_mxr(other) == 0, "nothing persisted after a failed save");
    C->fail_save = 0;
    no_live_handles("cache cases released every handle");
}

/* ---- run --------------------------------------------------------------------------- */
static void test_run_outputs(void)
{
    model1("A", 1, 3, 2, 2);
    ProviderConfig cfg = cfg_for(NV_PROV_FP32, NULL);
    ProviderCtx *ctx = make_ctx(&cfg);
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, k_shape, 4, 1, &prog) == NV_PROV_OK, "program");
    float a[12], b[12];
    for (int i = 0; i < 12; i++) {
        a[i] = 1.0f + (float)i;
        b[i] = 101.0f + (float)i;
    }
    ProviderTensor in = host_tensor("A", a, k_shape);
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "host run");
    CHECK(n_out == 1, "one output");
    CHECK(out && strcmp(out[0].name, "C") == 0, "output named after the ONNX graph output");
    CHECK(out && out[0].data_type == NV_PROV_FLOAT && out[0].device == 0 && !out[0].strides,
          "host float32 contiguous output");
    CHECK(out && out[0].shape_len == 4 && out[0].shape[0] == 1 && out[0].shape[1] == 3 &&
              out[0].shape[3] == 2,
          "output shape");
    CHECK(out && ((const float *)out[0].ptr)[0] == 1.0f && ((const float *)out[0].ptr)[11] == 12.0f,
          "identity output values");

    /* New input buffer, then new contents in the same buffer. */
    in.ptr = b;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "run with new buffer");
    CHECK(((const float *)out[0].ptr)[0] == 101.0f, "output follows the new input buffer");
    b[0] = -5.0f;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "run same buffer");
    CHECK(((const float *)out[0].ptr)[0] == -5.0f, "output follows updated input contents");

    /* Output data types follow the compiled program. */
    C->n_outputs = 3;
    C->output_type[0] = FAKE_MGX_FLOAT;
    C->output_type[1] = FAKE_MGX_HALF;
    C->output_type[2] = FAKE_MGX_INT64;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "three outputs");
    CHECK(n_out == 3, "all outputs returned");
    CHECK(out[0].data_type == NV_PROV_FLOAT && out[1].data_type == NV_PROV_HALF &&
              out[2].data_type == NV_PROV_INT64,
          "float/half/int64 outputs typed");
    CHECK(strcmp(out[0].name, "C") == 0 && out[1].name && out[2].name &&
              strcmp(out[1].name, out[2].name) != 0 && strcmp(out[1].name, "C") != 0,
          "outputs beyond the graph's named outputs have distinct names");
    C->output_type[0] = FAKE_MGX_UINT8;
    C->output_type[1] = FAKE_MGX_INT8;
    C->output_type[2] = FAKE_MGX_INT32;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "integer outputs");
    CHECK(out[0].data_type == NV_PROV_UINT8 && out[1].data_type == NV_PROV_DATA_INT8 &&
              out[2].data_type == NV_PROV_INT32,
          "uint8/int8/int32 outputs typed");
    C->output_type[1] = FAKE_MGX_DOUBLE;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_ERR_RUN,
          "output type outside ProviderDataType is a run error");
    CHECK(contains_ci(provider_error_string(ctx), "type"), "unsupported type explained");
    C->n_outputs = 0;
    memset(C->output_type, 0, sizeof C->output_type);
    C->fail_shape_type = 1;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_ERR_RUN,
          "unknown output type is a run error");
    C->fail_shape_type = 0;

    C->fail_run = 1;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_ERR_RUN,
          "program_run failure is NV_PROV_ERR_RUN");
    CHECK(provider_error_string(ctx)[0] != 0, "run failure explained");
    C->fail_run = 0;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "run recovers");
    CHECK(C->live_results == 1, "current output views hold one result");
    CHECK(provider_outputs_release(ctx, out) == NV_PROV_OK, "release");
    CHECK(C->live_results == 0, "release frees the run's outputs");
    provider_destroy(ctx);
    no_live_handles("run outputs released every handle");
}

static ProviderStatus run_once(const ProviderConfig *cfg, const ProviderTensor *in, int n_in,
                               ProviderCtx **keep)
{
    ProviderCtx *ctx = make_ctx(cfg);
    ProviderProgram *prog = NULL;
    ProviderStatus st = provider_program_get(ctx, k_shape, 4, 1, &prog);
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    if (st == NV_PROV_OK)
        st = provider_run(ctx, prog, in, n_in, &out, &n_out);
    if (keep)
        *keep = ctx;
    else
        provider_destroy(ctx);
    return st;
}

static void test_run_binding(void)
{
    ProviderConfig cfg = cfg_for(NV_PROV_FP32, NULL);
    float a[12], b[12];
    for (int i = 0; i < 12; i++) {
        a[i] = 1.0f + (float)i;
        b[i] = 50.0f + (float)i;
    }

    /* Inputs are matched by name, whatever their order. */
    model1("A", 1, 3, 2, 2);
    add_param("B", 0);
    ProviderCtx *ctx = make_ctx(&cfg);
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, k_shape, 4, 1, &prog) == NV_PROV_OK, "two-input program");
    ProviderTensor pair[2] = {host_tensor("B", b, k_shape), host_tensor("A", a, k_shape)};
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    CHECK(provider_run(ctx, prog, pair, 2, &out, &n_out) == NV_PROV_OK, "named inputs");
    CHECK(C->run_first == 1.0f, "input A bound to parameter A despite its position");
    /* Unnamed inputs bind by position when every parameter is supplied. */
    pair[0] = host_tensor(NULL, b, k_shape);
    pair[1] = host_tensor(NULL, a, k_shape);
    CHECK(provider_run(ctx, prog, pair, 2, &out, &n_out) == NV_PROV_OK, "positional inputs");
    CHECK(C->run_first == 50.0f, "first unnamed input bound to the first parameter");
    pair[0] = host_tensor("Z", b, k_shape);
    pair[1] = host_tensor("A", a, k_shape);
    CHECK(provider_run(ctx, prog, pair, 2, &out, &n_out) == NV_PROV_ERR_BAD_ARG,
          "unknown input name rejected");
    pair[0] = host_tensor("A", b, k_shape);
    CHECK(provider_run(ctx, prog, pair, 2, &out, &n_out) == NV_PROV_ERR_BAD_ARG,
          "the same parameter twice rejected");
    CHECK(provider_run(ctx, prog, pair, 1, &out, &n_out) == NV_PROV_ERR_RUN,
          "a missing parameter needs device storage the host-only build cannot provide");
    provider_destroy(ctx);

    /* Tensors that differ from the compiled program never reach MIGraphX. */
    model1("A", 1, 3, 2, 2);
    int64_t flat[2] = {1, 12};
    ProviderTensor t = {.name = "A", .ptr = a, .shape = flat, .shape_len = 2};
    CHECK(run_once(&cfg, &t, 1, NULL) == NV_PROV_ERR_BAD_ARG, "rank mismatch rejected");
    int64_t wide[4] = {1, 3, 2, 3};
    float w[18] = {0};
    t = host_tensor("A", w, wide);
    CHECK(run_once(&cfg, &t, 1, NULL) == NV_PROV_ERR_BAD_ARG, "dimension mismatch rejected");
    CHECK(C->run_calls == 0, "mismatched tensors never run");
    model1("A", 1, 3, 2, 2);
    C->param_type[0] = FAKE_MGX_HALF;
    t = host_tensor("A", a, k_shape);
    CHECK(run_once(&cfg, &t, 1, NULL) == NV_PROV_ERR_BAD_ARG,
          "float32 view of a half-precision parameter rejected");

    /* Pad-to-fixed: a smaller host batch is padded with zeros to the compiled batch. */
    model1("A", 0, 3, 2, 2);
    ProviderConfig fixed = cfg;
    fixed.batch_mode = 1;
    fixed.batch_fixed = 4;
    t = host_tensor("A", a, k_shape);
    CHECK(run_once(&fixed, &t, 1, &ctx) == NV_PROV_OK, "padded host run");
    CHECK(C->run_first == 1.0f, "padded input starts with the caller's data");
    provider_destroy(ctx);
    int64_t five[4] = {5, 3, 2, 2};
    float f5[60] = {0};
    t = host_tensor("A", f5, five);
    CHECK(run_once(&fixed, &t, 1, NULL) == NV_PROV_ERR_BAD_ARG, "batch above batch_fixed");

    /* Device tensors compile an offload_copy=0 program and need the HIP runtime. */
    model1("A", 1, 3, 2, 2);
    t = host_tensor("A", (const void *)(uintptr_t)0x1000, k_shape);
    t.device = 1;
    CHECK(run_once(&cfg, &t, 1, &ctx) == NV_PROV_ERR_RUN, "device tensor without HIP");
    CHECK(C->offload_copy == 0, "device program compiled without offload_copy");
    CHECK(contains_ci(provider_error_string(ctx), "hip"), "missing HIP runtime explained");
    CHECK(C->run_calls == 0, "device tensor never reaches MIGraphX without HIP");
    provider_destroy(ctx);

    /* Binding and metadata failures are run errors. */
    struct {
        const char *what;
        int *flag;
    } cases[] = {
        {"argument_create", &C->fail_argument_create},
        {"parameters_add", &C->fail_params_add},
        {"get_parameter_shapes", &C->fail_parameter_shapes},
        {"shape_lengths", &C->fail_shape_lengths},
        {"parameters_create", &C->fail_params_create},
    };
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        model1("A", 1, 3, 2, 2);
        *cases[i].flag = 1;
        t = host_tensor("A", a, k_shape);
        CHECK(run_once(&cfg, &t, 1, &ctx) == NV_PROV_ERR_RUN, cases[i].what);
        CHECK(provider_error_string(ctx)[0] != 0, "binding failure explained");
        *cases[i].flag = 0;
        ProviderProgram *p = NULL;
        CHECK(provider_program_get(ctx, k_shape, 4, 1, &p) == NV_PROV_OK, "program again");
        CHECK(provider_run(ctx, p, &t, 1, &out, &n_out) == NV_PROV_OK,
              "run succeeds once the failure clears");
        provider_destroy(ctx);
    }

    /* Programs without usable parameter metadata cannot run. */
    model1("A", 1, 3, 2, 2);
    C->n_params = 0;
    t = host_tensor("A", a, k_shape);
    CHECK(run_once(&cfg, &t, 1, NULL) == NV_PROV_ERR_RUN, "program without parameters");
    model1("A", 1, 3, 2, 2);
    for (int i = 1; i < 17; i++) {
        char name[16];
        snprintf(name, sizeof name, "p%d", i);
        add_param(name, 0);
    }
    CHECK(run_once(&cfg, &t, 1, NULL) == NV_PROV_ERR_RUN, "seventeen parameters");
    no_live_handles("binding cases released every handle");
}

/* Destroying one context leaves another context's programs runnable. */
static void test_independent_contexts(void)
{
    model1("A", 1, 3, 2, 2);
    ProviderConfig cfg = cfg_for(NV_PROV_FP32, NULL);
    ProviderCtx *first = make_ctx(&cfg), *second = make_ctx(&cfg);
    ProviderProgram *p1 = NULL, *p2 = NULL;
    CHECK(provider_program_get(first, k_shape, 4, 1, &p1) == NV_PROV_OK, "first program");
    CHECK(provider_program_get(second, k_shape, 4, 1, &p2) == NV_PROV_OK, "second program");
    float a[12];
    for (int i = 0; i < 12; i++)
        a[i] = 2.0f * (float)i;
    ProviderTensor in = host_tensor("A", a, k_shape);
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    CHECK(provider_run(first, p1, &in, 1, &out, &n_out) == NV_PROV_OK, "first run");
    CHECK(provider_run(second, p2, &in, 1, &out, &n_out) == NV_PROV_OK, "second run");
    CHECK(provider_destroy(first) == NV_PROV_OK, "destroy first");
    a[11] = -1.0f;
    CHECK(provider_run(second, p2, &in, 1, &out, &n_out) == NV_PROV_OK,
          "second context runs after the first is destroyed");
    CHECK(((const float *)out[0].ptr)[11] == -1.0f, "second context output");
    CHECK(provider_destroy(second) == NV_PROV_OK, "destroy second");
    no_live_handles("independent contexts released every handle");
}

/* MAINSTREAM_MIGRAPHX_GRAPH=1 is an opt-in; without the HIP graph APIs runs stay
 * ordinary and correct (docs/taskpackets/993-backend-latency.md). */
static void test_graph_opt_in_without_hip(void)
{
    setenv("MAINSTREAM_MIGRAPHX_GRAPH", "1", 1);
    setenv("MAINSTREAM_NVINFER_TIMING", "1", 1);
    model1("A", 1, 3, 2, 2);
    ProviderConfig cfg = cfg_for(NV_PROV_FP32, NULL);
    ProviderCtx *ctx = make_ctx(&cfg);
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, k_shape, 4, 1, &prog) == NV_PROV_OK, "program");
    CHECK(mgx_graph_capture_scope(ctx, 1) == NV_PROV_OK, "open capture scope");
    float a[12];
    for (int i = 0; i < 12; i++)
        a[i] = (float)i;
    ProviderTensor in = host_tensor("A", a, k_shape);
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    for (unsigned r = 0; r < MGX_GRAPH_WARM_RUNS + 2; r++) {
        a[0] = (float)r;
        CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "graph opt-in run");
        CHECK(((const float *)out[0].ptr)[0] == (float)r, "graph opt-in run output");
    }
    CHECK(mgx_graph_capture_scope(ctx, 0) == NV_PROV_OK, "close capture scope");
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "run after sealing");
    provider_destroy(ctx);
    unsetenv("MAINSTREAM_MIGRAPHX_GRAPH");
    unsetenv("MAINSTREAM_NVINFER_TIMING");
    no_live_handles("graph opt-in released every handle");
}

static void test_probe(void)
{
    model1("A", 1, 3, 2, 2);
    ProviderConfig cfg = cfg_for(NV_PROV_FP32, NULL);
    ProviderCtx *ctx = make_ctx(&cfg);
    CHECK(provider_probe(ctx, g_model) == NV_PROV_OK, "supported model probes OK");
    CHECK(C->compile_calls == 1 && C->run_calls == 0, "probe compiles and never runs");
    CHECK(C->live_programs == 0, "probe keeps no program");
    C->fail_parse = 1;
    CHECK(provider_probe(ctx, g_model) == NV_PROV_ERR_MODEL, "probe parse failure");
    C->fail_parse = 0;
    setenv("MAINSTREAM_MIGRAPHX_ALLOW_REF", "1", 1);
    C->fail_gpu_compile = C->fail_ref_compile = 1;
    CHECK(provider_probe(ctx, g_model) == NV_PROV_ERR_MODEL, "probe compile failure is MODEL");
    unsetenv("MAINSTREAM_MIGRAPHX_ALLOW_REF");
    provider_destroy(ctx);
    no_live_handles("probe released every handle");
}

/* ---- reduced libraries ----------------------------------------------------------- */
static void test_minimal(void)
{
    /* No input-shape option: the model's own dims with the batch as the default. */
    model1("A", 0, 3, 2, 2);
    ProviderConfig cfg = cfg_for(NV_PROV_FP32, NULL);
    ProviderCtx *ctx = NULL;
    float a[12] = {3};
    ProviderTensor t = host_tensor("A", a, k_shape);
    CHECK(run_once(&cfg, &t, 1, &ctx) == NV_PROV_OK, "compile and run without optional APIs");
    CHECK(C->compiled_dims[0] == 1 && C->run_first == 3.0f, "batch from the default dimension");
    provider_destroy(ctx);

    ProviderConfig int8 = cfg_for(NV_PROV_INT8, NULL);
    model1("A", 1, 3, 2, 2);
    CHECK(get_status(&int8, NULL) == NV_PROV_OK, "uncalibrated INT8 needs no shape_create");
    snprintf(g_corpus, sizeof g_corpus, "%s/calib.txt", g_dir);
    write_corpus("A", 2);
    model1("A", 1, 3, 2, 2);
    CHECK(calibrated_get(&ctx) == NV_PROV_ERR_COMPILE,
          "calibration without the calibration APIs is a compile error");
    CHECK(contains_ci(provider_error_string(ctx), "calibration"), "missing API explained");
    CHECK(C->compile_calls == 0, "no uncalibrated INT8 substituted");
    provider_destroy(ctx);
    no_live_handles("minimal library released every handle");
}

static void test_noint8(void)
{
    ProviderConfig int8 = cfg_for(NV_PROV_INT8, NULL);
    ProviderCtx *ctx = NULL;
    model1("A", 1, 3, 2, 2);
    CHECK(get_status(&int8, &ctx) == NV_PROV_ERR_COMPILE, "INT8 without quantize_int8");
    CHECK(contains_ci(provider_error_string(ctx), "int8"), "missing quantize_int8 explained");
    CHECK(C->compile_calls == 0, "never compiled as another precision");
    provider_destroy(ctx);
    model1("A", 1, 3, 2, 2);
    int8.enable_fp16_fallback = 1;
    CHECK(get_status(&int8, NULL) == NV_PROV_OK, "fallback compiles FP16");
    CHECK(C->fp16_calls == 1, "fallback quantized to FP16");
    model1("A", 1, 3, 2, 2);
    ProviderConfig fp32 = cfg_for(NV_PROV_FP32, NULL);
    CHECK(get_status(&fp32, NULL) == NV_PROV_OK, "FP32 needs no INT8 API");
    no_live_handles("noint8 library released every handle");
}

static void test_unusable_library(const char *needle)
{
    ProviderConfig cfg = cfg_for(NV_PROV_FP32, NULL);
    ProviderCtx *ctx = NULL;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK,
          "provider_create does not need MIGraphX");
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, k_shape, 4, 1, &prog) == NV_PROV_ERR_MODEL,
          "unusable MIGraphX library: program_get fails");
    CHECK(strstr(provider_error_string(ctx), needle) != NULL, "library problem named");
    if (!strstr(provider_error_string(ctx), needle))
        fprintf(stderr, "  error_string: %s\n", provider_error_string(ctx));
    CHECK(provider_probe(ctx, g_model) == NV_PROV_ERR_MODEL, "probe fails too");
    float a[12] = {0};
    ProviderTensor t = host_tensor("A", a, k_shape);
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    ProviderCtx *other = NULL;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &other) == NV_PROV_OK, "second ctx");
    CHECK(provider_run(other, (ProviderProgram *)prog, &t, 0, &out, &n_out) == NV_PROV_ERR_BAD_ARG,
          "run arguments still validated");
    provider_destroy(other);
    provider_destroy(ctx);
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "full";
    snprintf(g_dir, sizeof g_dir, "/tmp/a4-raw-XXXXXX");
    CHECK(mkdtemp(g_dir) != NULL, "mkdtemp");
    snprintf(g_model, sizeof g_model, "%s/model.onnx", g_dir);
    CHECK(copy_file(A4_REPO_ROOT "/tests/models/tiny_add.onnx", g_model) == 0, "copy model");
    unsetenv("HIP_LIB");
    unsetenv("MAINSTREAM_MIGRAPHX_GRAPH");
    unsetenv("MAINSTREAM_MIGRAPHX_ALLOW_REF");

    if (strcmp(mode, "absent") == 0) {
        g_hide_system_mgx = 1;
        setenv("MIGRAPHX_LIB", "/nonexistent/libmigraphx_c.so", 1);
        test_unusable_library("libmigraphx_c");
    }
    else {
        const char *lib = getenv("MIGRAPHX_LIB");
        void *h = lib ? dlopen(lib, RTLD_LAZY | RTLD_LOCAL) : NULL;
        C = h ? (FakeMgxCtl *)dlsym(h, "fake_mgx_ctl") : NULL;
        if (!C) {
            fprintf(stderr, "FAIL: MIGRAPHX_LIB must name the stand-in library (%s)\n",
                    lib ? lib : "unset");
            return 1;
        }
        if (strcmp(mode, "full") == 0) {
            test_compile_shapes_and_precision();
            test_compile_failures();
            test_calibration();
            test_cache();
            test_run_outputs();
            test_run_binding();
            test_independent_contexts();
            test_graph_opt_in_without_hip();
            test_probe();
        }
        else if (strcmp(mode, "minimal") == 0)
            test_minimal();
        else if (strcmp(mode, "noint8") == 0)
            test_noint8();
        else if (strcmp(mode, "nosave") == 0)
            test_unusable_library("migraphx_save");
        else {
            fprintf(stderr, "FAIL: unknown mode %s\n", mode);
            return 1;
        }
        no_live_handles("every MIGraphX handle released at exit");
    }

    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES (%s)\n", g_fail, mode);
        return 1;
    }
    printf("all migraphx raw-binding tests passed (%s)\n", mode);
    return 0;
}
