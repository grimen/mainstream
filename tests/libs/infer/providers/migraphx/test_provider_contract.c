/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * provider.h contract cases the A4 conformance test (test_provider.c) does not reach.
 * The MIGraphX C-API boundary is a mock installed with mgx_set_api(); the provider
 * contract itself is never mocked.
 *
 * Contract sources:
 *   - provider.h: argument checks, status strings, error_string, lifecycle, outputs
 *     valid until the next run or provider_outputs_release, pad-to-fixed-batch,
 *     host/device tensors, probe is a dry compile, enable_fp16_fallback
 *   - int8_calib.h: the corpus is attached before provider_program_get, NULL clears
 *     it, it requires INT8 and changes the cache key
 *   - mgx_api.h: compile_calibrated is optional; graph capture scope admission
 *   - ONNX ModelProto (onnx.proto): output names are graph.output[i].name in graph
 *     order; unknown fields of any wire type are skipped by protobuf readers
 *
 * HIP is hidden from this process (dlopen of libamdhip64 fails): the mock device
 * pointers below are not HIP memory and must never reach a real HIP runtime.
 */
#define _POSIX_C_SOURCE 200809L
#include "int8_calib.h"
#include "mgx_api.h"
#include "provider.h"

#include <dirent.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

void *__real_dlopen(const char *path, int flags);
void *__wrap_dlopen(const char *path, int flags)
{
    if (path && strstr(path, "libamdhip64"))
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

/* ---- mock MIGraphX C-API boundary ----------------------------------------- */
static pthread_mutex_t g_mock_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_live_programs, g_parse_calls, g_compile_calls, g_load_calls, g_destroy_calls;
static int g_parse_fail, g_parse_fail_after, g_compile_fail, g_compile_fail_all;
static int g_calibrated_calls, g_calibrated_fail, g_calibrated_samples;
static char g_calibrated_name[64];
static int g_last_oc = -1;
static char g_save_path[512];
static char g_err[128];

/* Two-party rendezvous: each caller waits (bounded) until the other arrives. */
static int g_rendezvous_compile, g_rendezvous_load, g_arrived;
static void rendezvous(void)
{
    pthread_mutex_lock(&g_mock_lock);
    g_arrived++;
    pthread_mutex_unlock(&g_mock_lock);
    for (int i = 0; i < 2000; i++) {
        pthread_mutex_lock(&g_mock_lock);
        int n = g_arrived;
        pthread_mutex_unlock(&g_mock_lock);
        if (n >= 2)
            return;
        struct timespec ts = {0, 1000000};
        nanosleep(&ts, NULL);
    }
}

/* Run behaviour. */
static int g_run_status, g_run_n_out = 1, g_run_shape_len = 4, g_run_with_strides;
static int g_run_keep_on_fail, g_run_release_calls;
static const char *g_run_names[8] = {"output", "output1", "output2", "output3"};
static int64_t g_run_strides[16] = {12, 4, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
static int64_t g_run_shape[16] = {1, 3, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
static int64_t g_run_seen_shape[8];
static const void *g_run_seen_ptr;
static int g_run_seen_device;
static float g_run_seen_tail;
static int g_run_calls;
static int g_keep_token;

static int m_parse(const char *p, int batch, const int64_t *shape, int32_t n_dim, void **m)
{
    (void)p;
    (void)batch;
    (void)shape;
    (void)n_dim;
    pthread_mutex_lock(&g_mock_lock);
    g_parse_calls++;
    int fail = g_parse_fail || (g_parse_fail_after && g_parse_calls > g_parse_fail_after);
    pthread_mutex_unlock(&g_mock_lock);
    if (fail) {
        snprintf(g_err, sizeof g_err, "mock parse failed");
        return -1;
    }
    *m = malloc(8);
    pthread_mutex_lock(&g_mock_lock);
    g_live_programs++;
    pthread_mutex_unlock(&g_mock_lock);
    return 0;
}

static int m_compile(void *m, ProviderPrecision precision, int oc)
{
    (void)m;
    pthread_mutex_lock(&g_mock_lock);
    g_compile_calls++;
    g_last_oc = oc;
    pthread_mutex_unlock(&g_mock_lock);
    if (g_rendezvous_compile)
        rendezvous();
    if (g_compile_fail_all || (g_compile_fail && precision != NV_PROV_FP16) ||
        (g_compile_fail && oc == 0)) {
        snprintf(g_err, sizeof g_err, "mock compile failed");
        return -1;
    }
    return 0;
}

static int m_compile_calibrated(void *m, ProviderPrecision precision, int oc,
                                const NvInt8Calib *calib)
{
    (void)m;
    (void)oc;
    g_calibrated_calls++;
    g_calibrated_samples = calib ? calib->nsamples : -1;
    snprintf(g_calibrated_name, sizeof g_calibrated_name, "%s", calib ? calib->name : "");
    if (g_calibrated_fail || precision != NV_PROV_INT8) {
        snprintf(g_err, sizeof g_err, "mock calibrated compile failed");
        return -1;
    }
    return 0;
}

static int m_save(void *pr, const char *path)
{
    (void)pr;
    snprintf(g_save_path, sizeof g_save_path, "%s", path);
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    fputs("mxr", f);
    fclose(f);
    return 0;
}

static int m_load(const char *path, void **pr)
{
    (void)path;
    pthread_mutex_lock(&g_mock_lock);
    g_load_calls++;
    pthread_mutex_unlock(&g_mock_lock);
    if (g_rendezvous_load)
        rendezvous();
    *pr = malloc(8);
    pthread_mutex_lock(&g_mock_lock);
    g_live_programs++;
    pthread_mutex_unlock(&g_mock_lock);
    return 0;
}

static void m_destroy(void *p)
{
    pthread_mutex_lock(&g_mock_lock);
    g_destroy_calls++;
    if (p)
        g_live_programs--;
    pthread_mutex_unlock(&g_mock_lock);
    free(p);
}

static int m_run(void *prog, const ProviderTensor *in, int32_t n_in, ProviderTensor *out,
                 int32_t *n_out, int32_t out_cap, void **keep)
{
    (void)prog;
    (void)n_in;
    g_run_calls++;
    g_run_seen_ptr = in[0].ptr;
    g_run_seen_device = in[0].device;
    for (int d = 0; d < in[0].shape_len && d < 8; d++)
        g_run_seen_shape[d] = in[0].shape[d];
    if (!in[0].device && in[0].ptr) {
        size_t n = 1;
        for (int d = 0; d < in[0].shape_len; d++)
            n *= (size_t)in[0].shape[d];
        g_run_seen_tail = ((const float *)in[0].ptr)[n - 1];
    }
    if (g_run_status != 0) {
        *keep = g_run_keep_on_fail ? &g_keep_token : NULL;
        snprintf(g_err, sizeof g_err, "mock run failed");
        return g_run_status;
    }
    *keep = &g_keep_token;
    int n = g_run_n_out < out_cap ? g_run_n_out : out_cap;
    for (int i = 0; i < n; i++) {
        out[i] = in[0];
        out[i].name = g_run_names[i];
        out[i].shape = g_run_shape;
        out[i].shape_len = g_run_shape_len;
        out[i].strides = g_run_with_strides ? g_run_strides : NULL;
    }
    *n_out = g_run_n_out;
    return 0;
}

static void m_run_release(void *keep)
{
    if (keep == &g_keep_token)
        g_run_release_calls++;
}

static const char *m_last_error(void)
{
    return g_err;
}

static MgxApi g_mock = {
    .parse_onnx = m_parse,
    .compile = m_compile,
    .compile_calibrated = m_compile_calibrated,
    .save = m_save,
    .load = m_load,
    .destroy = m_destroy,
    .run = m_run,
    .run_release = m_run_release,
    .last_error = m_last_error,
};

/* ---- helpers --------------------------------------------------------------- */
static char g_dir[64];
static char g_model[256];

static int write_file(const char *path, const void *bytes, size_t n)
{
    FILE *f = fopen(path, "wb");
    if (!f)
        return -1;
    size_t w = n ? fwrite(bytes, 1, n, f) : 0;
    return (fclose(f) == 0 && w == n) ? 0 : -1;
}

static ProviderConfig cfg_for(const char *model, const char *cache)
{
    ProviderConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.model_path = model;
    cfg.cache_dir = cache;
    cfg.precision = NV_PROV_FP32;
    return cfg;
}

static ProviderCtx *make_ctx(const ProviderConfig *cfg)
{
    ProviderCtx *ctx = NULL;
    CHECK(provider_create(cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK && ctx, "provider_create");
    return ctx;
}

static void reset_mock(void)
{
    g_parse_fail = g_parse_fail_after = g_compile_fail = g_compile_fail_all = 0;
    g_calibrated_fail = 0;
    g_run_status = 0;
    g_run_n_out = 1;
    g_run_shape_len = 4;
    g_run_with_strides = 0;
    g_run_keep_on_fail = 0;
    g_rendezvous_compile = g_rendezvous_load = g_arrived = 0;
    g_err[0] = 0;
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

/* ---- provider_create / introspection --------------------------------------- */
static void test_create_arguments(void)
{
    ProviderCtx *ctx = NULL;
    ProviderConfig cfg = cfg_for(g_model, NULL);
    CHECK(provider_create(NULL, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_ERR_BAD_ARG, "NULL config");
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, NULL) == NV_PROV_ERR_BAD_ARG, "NULL out");
    ProviderConfig no_model = cfg_for(NULL, NULL);
    CHECK(provider_create(&no_model, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_ERR_BAD_ARG,
          "NULL model_path");
    CHECK(provider_create(&cfg, NV_PROV_ORT_MGX_EP, &ctx) == NV_PROV_ERR_UNSUPPORTED,
          "ORT EP kind is not this provider");
    CHECK(provider_create(&cfg, NV_PROV_OPENVINO, &ctx) == NV_PROV_ERR_UNSUPPORTED,
          "reserved OpenVINO kind");
    for (int i = 0; i < 8; i++) {
        ProviderConfig r = cfg;
        r.reserved[i] = 7;
        CHECK(provider_create(&r, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_ERR_BAD_ARG,
              "every reserved word must be zero");
    }
    char long_path[600];
    memset(long_path, 'm', sizeof long_path - 1);
    long_path[sizeof long_path - 1] = 0;
    ProviderConfig lp = cfg_for(long_path, NULL);
    CHECK(provider_create(&lp, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_ERR_BAD_ARG,
          "over-long model path rejected, not truncated");
    ProviderConfig lc = cfg_for(g_model, long_path);
    CHECK(provider_create(&lc, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_ERR_BAD_ARG,
          "over-long cache dir rejected, not truncated");

    /* The context owns copies of the configuration strings. */
    char model_copy[256], cache_copy[256];
    snprintf(model_copy, sizeof model_copy, "%s", g_model);
    snprintf(cache_copy, sizeof cache_copy, "%s/owned-cache", g_dir);
    ProviderConfig owned = cfg_for(model_copy, cache_copy);
    ctx = make_ctx(&owned);
    memset(model_copy, 0, sizeof model_copy);
    memset(cache_copy, 0, sizeof cache_copy);
    int64_t shape[4] = {1, 3, 2, 2};
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK && prog,
          "config strings may be released after provider_create");
    char expect_dir[256];
    snprintf(expect_dir, sizeof expect_dir, "%s/owned-cache/", g_dir);
    CHECK(strncmp(g_save_path, expect_dir, strlen(expect_dir)) == 0,
          "cache_dir copied at provider_create; program persisted there");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
}

static void test_introspection(void)
{
    static const ProviderStatus all[] = {
        NV_PROV_OK,      NV_PROV_ERR_BAD_ARG, NV_PROV_ERR_MODEL, NV_PROV_ERR_COMPILE,
        NV_PROV_ERR_RUN, NV_PROV_ERR_DEVICE,  NV_PROV_ERR_CACHE, NV_PROV_ERR_UNSUPPORTED,
    };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        const char *s = provider_status_string(all[i]);
        CHECK(s && s[0] && strcmp(s, "?") != 0, "every status has a description");
        for (size_t j = 0; j < i; j++)
            CHECK(strcmp(s, provider_status_string(all[j])) != 0, "status descriptions distinct");
    }
    CHECK(provider_status_string((ProviderStatus)99) != NULL, "unknown status still a string");
    CHECK(provider_error_string(NULL) != NULL && provider_error_string(NULL)[0],
          "error_string(NULL) is a non-empty string");
    CHECK(provider_api_version() == NV_PROVIDER_API_VERSION, "api version");
    /* Only the real MIGraphX compile path records a target; mocks never do. */
    CHECK(strcmp(provider_compile_target(), "") == 0, "no compile target before a real compile");
}

/* ---- provider_program_get --------------------------------------------------- */
static void test_program_get_errors(void)
{
    reset_mock();
    ProviderConfig cfg = cfg_for(g_model, NULL);
    ProviderCtx *ctx = make_ctx(&cfg);
    int64_t shape[4] = {1, 3, 2, 2};
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(NULL, shape, 4, 1, &prog) == NV_PROV_ERR_BAD_ARG, "NULL ctx");
    CHECK(provider_program_get(ctx, shape, 4, 1, NULL) == NV_PROV_ERR_BAD_ARG, "NULL out");
    CHECK(provider_program_get(ctx, shape, 4, 0, &prog) == NV_PROV_ERR_BAD_ARG, "batch 0");
    CHECK(provider_program_get(ctx, shape, -1, 1, &prog) == NV_PROV_ERR_BAD_ARG, "negative rank");

    g_parse_fail = 1;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_ERR_MODEL,
          "parse failure is NV_PROV_ERR_MODEL");
    CHECK(strstr(provider_error_string(ctx), "mock parse failed") != NULL,
          "error_string carries the backend detail");
    g_parse_fail = 0;
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");

    /* An unreadable model is a model error, before any parse. */
    char missing[300];
    snprintf(missing, sizeof missing, "%s/absent.onnx", g_dir);
    ProviderConfig mc = cfg_for(missing, NULL);
    ctx = make_ctx(&mc);
    int parses = g_parse_calls;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_ERR_MODEL,
          "missing model file is NV_PROV_ERR_MODEL");
    CHECK(g_parse_calls == parses, "missing model never reaches the parser");
    CHECK(provider_error_string(ctx)[0] != 0, "missing model reported in error_string");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");

    /* Pad-to-fixed with no fixed batch cannot resolve a program. */
    ProviderConfig fixed = cfg_for(g_model, NULL);
    fixed.batch_mode = 1;
    fixed.batch_fixed = 0;
    ctx = make_ctx(&fixed);
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_ERR_BAD_ARG,
          "batch_mode 1 needs batch_fixed > 0");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
}

static void test_fp16_fallback_errors(void)
{
    reset_mock();
    ProviderConfig cfg = cfg_for(g_model, NULL);
    cfg.enable_fp16_fallback = 1;
    int64_t shape[4] = {1, 3, 2, 2};
    ProviderProgram *prog = NULL;

    /* The downgrade re-parses the model; a parse failure there is a compile failure. */
    ProviderCtx *ctx = make_ctx(&cfg);
    g_compile_fail = 1;
    g_parse_fail_after = g_parse_calls + 1;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_ERR_COMPILE,
          "fallback re-parse failure is NV_PROV_ERR_COMPILE");
    CHECK(provider_error_string(ctx)[0] != 0, "fallback re-parse failure reported");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
    CHECK(g_live_programs == 0, "no program leaked by a failed fallback re-parse");

    /* Downgrade that also fails is a compile error, not a silent FP32/INT8 program. */
    reset_mock();
    ctx = make_ctx(&cfg);
    g_compile_fail_all = 1;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_ERR_COMPILE,
          "failed FP16 fallback is NV_PROV_ERR_COMPILE");
    CHECK(strstr(provider_error_string(ctx), "mock compile failed") != NULL,
          "fallback failure detail");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
    CHECK(g_live_programs == 0, "no program leaked by a failed fallback compile");

    /* Fallback never applies to a model that is already FP16. */
    reset_mock();
    ProviderConfig f16 = cfg;
    f16.precision = NV_PROV_FP16;
    ctx = make_ctx(&f16);
    g_compile_fail_all = 1;
    int compiles = g_compile_calls;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_ERR_COMPILE,
          "FP16 compile failure has nothing to fall back to");
    CHECK(g_compile_calls == compiles + 1, "FP16 compile is attempted once");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
    reset_mock();
}

/* ---- provider_probe ---------------------------------------------------------- */
static void test_probe(void)
{
    reset_mock();
    ProviderConfig cfg = cfg_for(g_model, NULL);
    ProviderCtx *ctx = make_ctx(&cfg);
    CHECK(provider_probe(NULL, g_model) == NV_PROV_ERR_BAD_ARG, "probe NULL ctx");
    CHECK(provider_probe(ctx, NULL) == NV_PROV_ERR_BAD_ARG, "probe NULL path");
    int live = g_live_programs;
    CHECK(provider_probe(ctx, g_model) == NV_PROV_OK, "supported model probes OK");
    CHECK(g_live_programs == live, "dry compile keeps no program");
    CHECK(count_mxr(g_dir) == 0, "probe persists nothing");
    int64_t shape[4] = {1, 3, 2, 2};
    ProviderProgram *prog = NULL;
    int compiles = g_compile_calls;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK, "program_get after probe");
    CHECK(g_compile_calls == compiles + 1, "probe did not populate the program cache");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
}

/* ---- concurrent program_get --------------------------------------------------- */
typedef struct GetArgs {
    ProviderCtx *ctx;
    ProviderProgram *prog;
    ProviderStatus st;
} GetArgs;

static void *get_thread(void *p)
{
    GetArgs *a = p;
    int64_t shape[4] = {1, 3, 2, 2};
    a->st = provider_program_get(a->ctx, shape, 4, 1, &a->prog);
    return NULL;
}

static void race_two(ProviderCtx *ctx, GetArgs out[2])
{
    pthread_t t[2];
    for (int i = 0; i < 2; i++) {
        out[i].ctx = ctx;
        out[i].prog = NULL;
        out[i].st = NV_PROV_ERR_RUN;
        pthread_create(&t[i], NULL, get_thread, &out[i]);
    }
    for (int i = 0; i < 2; i++)
        pthread_join(t[i], NULL);
}

static void test_concurrent_program_get(void)
{
    char cache[300];
    snprintf(cache, sizeof cache, "%s/race-cache", g_dir);

    /* Compile miss on two threads: both resolve to the same program; the loser's
     * duplicate is released, not leaked or inserted twice. */
    reset_mock();
    ProviderConfig cfg = cfg_for(g_model, cache);
    ProviderCtx *ctx = make_ctx(&cfg);
    g_rendezvous_compile = 1;
    GetArgs r[2];
    int destroys = g_destroy_calls, compiles = g_compile_calls;
    race_two(ctx, r);
    CHECK(r[0].st == NV_PROV_OK && r[1].st == NV_PROV_OK, "concurrent compile misses succeed");
    CHECK(r[0].prog && r[0].prog == r[1].prog, "concurrent compile misses share one program");
    CHECK(g_destroy_calls == destroys + (g_compile_calls - compiles >= 2 ? 1 : 0),
          "duplicate compiled program released");
    CHECK(g_live_programs == 1, "exactly one live program after the race");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
    CHECK(g_live_programs == 0, "provider_destroy releases the program");

    /* Disk-cache hit on two threads of a fresh context. */
    reset_mock();
    ctx = make_ctx(&cfg);
    g_rendezvous_load = 1;
    int loads = g_load_calls;
    destroys = g_destroy_calls;
    race_two(ctx, r);
    CHECK(r[0].st == NV_PROV_OK && r[1].st == NV_PROV_OK, "concurrent disk hits succeed");
    CHECK(r[0].prog && r[0].prog == r[1].prog, "concurrent disk hits share one program");
    CHECK(g_load_calls > loads, "programs came from the cache directory");
    CHECK(g_destroy_calls == destroys + (g_load_calls - loads >= 2 ? 1 : 0),
          "duplicate loaded program released");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
    CHECK(g_live_programs == 0, "no program leaked after concurrent loads");
    reset_mock();
}

/* ---- INT8 calibration attachment --------------------------------------------- */
static void write_corpus(const char *path, const char *name, const char *shape, int samples,
                         int numel)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "open corpus");
    if (!f)
        return;
    fprintf(f, "mainstream-int8-calib 1\nname %s\nshape %s\nsamples %d\n", name, shape, samples);
    for (int s = 0; s < samples; s++) {
        for (int i = 0; i < numel; i++)
            fprintf(f, "%s%g", i ? " " : "", (double)(s + 1) * 0.5);
        fputc('\n', f);
    }
    fclose(f);
}

static void test_int8_calibration_attach(void)
{
    reset_mock();
    char corpus[300];
    snprintf(corpus, sizeof corpus, "%s/calib.txt", g_dir);
    write_corpus(corpus, "A", "1 3 2 2", 2, 12);
    int64_t shape[4] = {1, 3, 2, 2};
    ProviderProgram *prog = NULL;

    CHECK(provider_set_int8_calibration(NULL, corpus) == NV_PROV_ERR_BAD_ARG, "NULL ctx");

    /* Requires INT8 precision. */
    ProviderConfig fp32 = cfg_for(g_model, NULL);
    ProviderCtx *ctx = make_ctx(&fp32);
    CHECK(provider_set_int8_calibration(ctx, corpus) == NV_PROV_OK, "attach to FP32 ctx");
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_ERR_BAD_ARG,
          "calibration corpus with non-INT8 precision rejected");
    CHECK(strstr(provider_error_string(ctx), "INT8") != NULL, "error names INT8");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");

    ProviderConfig i8 = fp32;
    i8.precision = NV_PROV_INT8;

    /* Rank of the corpus must match the requested input shape. */
    ctx = make_ctx(&i8);
    CHECK(provider_set_int8_calibration(ctx, corpus) == NV_PROV_OK, "attach");
    int64_t chw[3] = {3, 2, 2};
    CHECK(provider_program_get(ctx, chw, 3, 1, &prog) == NV_PROV_ERR_BAD_ARG,
          "corpus rank differs from input rank");
    CHECK(strstr(provider_error_string(ctx), "rank") != NULL, "rank mismatch is named");

    /* NULL and "" clear the corpus: the plain INT8 compile is used. */
    int calibrated = g_calibrated_calls;
    CHECK(provider_set_int8_calibration(ctx, NULL) == NV_PROV_OK, "NULL clears the corpus");
    CHECK(provider_error_string(ctx)[0] == 0, "clearing leaves no error");
    CHECK(provider_program_get(ctx, chw, 3, 1, &prog) == NV_PROV_OK,
          "cleared corpus no longer constrains the shape");
    CHECK(g_calibrated_calls == calibrated, "cleared corpus is not applied");

    /* Too late once a program exists. */
    CHECK(provider_set_int8_calibration(ctx, corpus) == NV_PROV_ERR_BAD_ARG,
          "corpus after compile rejected");
    CHECK(strstr(provider_error_string(ctx), "before") != NULL, "late attach explained");
    CHECK(provider_set_int8_calibration(ctx, "") == NV_PROV_ERR_BAD_ARG,
          "clearing after compile also rejected");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");

    /* "" clears too; a rejected file leaves an actionable error and no corpus. */
    ctx = make_ctx(&i8);
    CHECK(provider_set_int8_calibration(ctx, corpus) == NV_PROV_OK, "attach");
    CHECK(provider_set_int8_calibration(ctx, "") == NV_PROV_OK, "empty path clears");
    char bad[300];
    snprintf(bad, sizeof bad, "%s/bad-calib.txt", g_dir);
    const char *trt = "TRT-8601-EntropyCalibration2\n";
    CHECK(write_file(bad, trt, strlen(trt)) == 0, "write TRT cache");
    CHECK(provider_set_int8_calibration(ctx, bad) == NV_PROV_ERR_BAD_ARG,
          "TensorRT calibration cache rejected");
    CHECK(strstr(provider_error_string(ctx), "TensorRT") != NULL, "rejection reason reported");
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK,
          "rejected corpus is not attached");
    CHECK(g_calibrated_calls == calibrated, "nothing calibrated after a rejected corpus");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");

    /* A backend without compile_calibrated cannot apply a corpus: it must not
     * silently compile uncalibrated INT8. */
    MgxApi no_cal = g_mock;
    no_cal.compile_calibrated = NULL;
    mgx_set_api(&no_cal);
    ctx = make_ctx(&i8);
    CHECK(provider_set_int8_calibration(ctx, corpus) == NV_PROV_OK, "attach");
    int compiles = g_compile_calls;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_ERR_COMPILE,
          "calibration without compile_calibrated is NV_PROV_ERR_COMPILE");
    CHECK(g_compile_calls == compiles, "no uncalibrated compile substituted");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
    CHECK(g_live_programs == 0, "parsed program released on that failure");
    mgx_set_api(&g_mock);

    /* Calibrated compile failure without fallback is a compile error; with
     * enable_fp16_fallback it downgrades to an uncalibrated FP16 program. */
    ctx = make_ctx(&i8);
    CHECK(provider_set_int8_calibration(ctx, corpus) == NV_PROV_OK, "attach");
    g_calibrated_fail = 1;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_ERR_COMPILE,
          "calibrated compile failure");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
    ProviderConfig i8fb = i8;
    i8fb.enable_fp16_fallback = 1;
    i8fb.cache_dir = g_dir;
    ctx = make_ctx(&i8fb);
    CHECK(provider_set_int8_calibration(ctx, corpus) == NV_PROV_OK, "attach");
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK, "fallback succeeds");
    CHECK(strstr(g_save_path, "fp16") != NULL && strstr(g_save_path, "int8") == NULL,
          "downgraded program is cached as FP16, never as INT8");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
    g_calibrated_fail = 0;

    /* The corpus handed to the backend is the attached one. */
    ctx = make_ctx(&i8);
    CHECK(provider_set_int8_calibration(ctx, corpus) == NV_PROV_OK, "attach");
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK, "calibrated compile");
    CHECK(g_calibrated_samples == 2 && strcmp(g_calibrated_name, "A") == 0,
          "backend receives the attached corpus");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
    remove(bad);
    remove(corpus);
    reset_mock();
}

/* ---- provider_run ---------------------------------------------------------------- */
static void test_run_arguments(void)
{
    reset_mock();
    ProviderConfig cfg = cfg_for(g_model, NULL);
    ProviderCtx *ctx = make_ctx(&cfg);
    int64_t shape[4] = {1, 3, 2, 2};
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK, "program");
    float data[12] = {0};
    ProviderTensor in = {.name = "A", .ptr = data, .shape = shape, .shape_len = 4};
    ProviderTensor many[9];
    for (int i = 0; i < 9; i++)
        many[i] = in;
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    CHECK(provider_run(NULL, prog, &in, 1, &out, &n_out) == NV_PROV_ERR_BAD_ARG, "NULL ctx");
    CHECK(provider_run(ctx, NULL, &in, 1, &out, &n_out) == NV_PROV_ERR_BAD_ARG, "NULL program");
    CHECK(provider_run(ctx, prog, NULL, 1, &out, &n_out) == NV_PROV_ERR_BAD_ARG, "NULL inputs");
    CHECK(provider_run(ctx, prog, &in, 0, &out, &n_out) == NV_PROV_ERR_BAD_ARG, "zero inputs");
    CHECK(provider_run(ctx, prog, many, 9, &out, &n_out) == NV_PROV_ERR_BAD_ARG, "nine inputs");
    CHECK(provider_run(ctx, prog, &in, 1, NULL, &n_out) == NV_PROV_ERR_BAD_ARG, "NULL outputs");
    CHECK(provider_run(ctx, prog, &in, 1, &out, NULL) == NV_PROV_ERR_BAD_ARG, "NULL n_outputs");

    int runs = g_run_calls;
    ProviderTensor bad = in;
    bad.ptr = NULL;
    CHECK(provider_run(ctx, prog, &bad, 1, &out, &n_out) == NV_PROV_ERR_BAD_ARG, "NULL data");
    bad = in;
    int64_t zero_dim[4] = {1, 0, 2, 2};
    bad.shape = zero_dim;
    CHECK(provider_run(ctx, prog, &bad, 1, &out, &n_out) == NV_PROV_ERR_BAD_ARG, "empty dim");
    bad = in;
    int64_t neg_stride[4] = {12, 4, 2, -1};
    bad.strides = neg_stride;
    CHECK(provider_run(ctx, prog, &bad, 1, &out, &n_out) == NV_PROV_ERR_BAD_ARG,
          "negative stride rejected");
    bad = in;
    bad.shape_len = 9;
    CHECK(provider_run(ctx, prog, &bad, 1, &out, &n_out) == NV_PROV_ERR_BAD_ARG, "rank 9");
    CHECK(g_run_calls == runs, "rejected inputs never reach the backend");

    /* Contiguous explicit strides, including size-1 dims with any stride, are fine. */
    int64_t contiguous[4] = {99, 4, 2, 1};
    ProviderTensor strided = in;
    strided.strides = contiguous;
    CHECK(provider_run(ctx, prog, &strided, 1, &out, &n_out) == NV_PROV_OK,
          "contiguous strides with a free size-1 stride accepted");

    /* Mixed host and device inputs. */
    ProviderTensor pair[2] = {in, in};
    pair[1].name = "B";
    pair[1].device = 1;
    pair[1].ptr = (void *)(uintptr_t)0x1000;
    CHECK(provider_run(ctx, prog, pair, 2, &out, &n_out) == NV_PROV_ERR_BAD_ARG,
          "mixed host/device inputs rejected");
    CHECK(strstr(provider_error_string(ctx), "mixed") != NULL, "mixed inputs explained");

    CHECK(provider_outputs_release(NULL, NULL) == NV_PROV_ERR_BAD_ARG, "release NULL ctx");

    /* A backend without a run entry point cannot run. */
    MgxApi no_run = g_mock;
    no_run.run = NULL;
    mgx_set_api(&no_run);
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_ERR_RUN, "unbound run");
    CHECK(provider_error_string(ctx)[0] != 0, "unbound run explained");
    mgx_set_api(&g_mock);
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
}

static void test_run_failures_and_views(void)
{
    reset_mock();
    ProviderConfig cfg = cfg_for(g_model, NULL);
    ProviderCtx *ctx = make_ctx(&cfg);
    int64_t shape[4] = {1, 3, 2, 2};
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK, "program");
    float data[12];
    for (int i = 0; i < 12; i++)
        data[i] = (float)i;
    ProviderTensor in = {.name = "A", .ptr = data, .shape = shape, .shape_len = 4};
    ProviderTensor *out = NULL;
    int32_t n_out = 0;

    /* Backend failure maps to NV_PROV_ERR_RUN; backend state it handed back is released. */
    g_run_status = 5;
    g_run_keep_on_fail = 1;
    int releases = g_run_release_calls;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_ERR_RUN, "backend failure");
    CHECK(strstr(provider_error_string(ctx), "mock run failed") != NULL, "run failure detail");
    CHECK(g_run_release_calls == releases + 1, "failed run state released");
    g_run_status = 0;
    g_run_keep_on_fail = 0;

    /* A backend reporting more outputs than the provider can hold is a run error. */
    g_run_n_out = 9;
    releases = g_run_release_calls;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_ERR_RUN, "nine outputs");
    CHECK(g_run_release_calls == releases + 1, "over-full run state released");
    g_run_n_out = 1;

    /* Strides and rank of each output are copied into ctx-owned views. */
    g_run_with_strides = 1;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "strided output");
    CHECK(n_out == 1 && out[0].strides && out[0].strides != g_run_strides,
          "output strides are a ctx-owned copy");
    CHECK(out[0].strides && out[0].strides[0] == 12 && out[0].strides[3] == 1,
          "output strides preserved");
    g_run_with_strides = 0;

    /* Out-of-range ranks from the backend are clamped to the view capacity. */
    g_run_shape_len = 12;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "rank 12 output");
    CHECK(out[0].shape_len == 8, "rank clamped to 8");
    g_run_shape_len = -3;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "negative rank output");
    CHECK(out[0].shape_len == 0, "negative rank clamped to 0");
    g_run_shape_len = 4;

    /* Each run releases the previous run's backend state exactly once; release
     * then destroy do not release twice. */
    releases = g_run_release_calls;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "run");
    CHECK(g_run_release_calls == releases + 1, "previous views released by the next run");
    CHECK(provider_outputs_release(ctx, out) == NV_PROV_OK, "release");
    CHECK(g_run_release_calls == releases + 2, "release frees the current views");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
    CHECK(g_run_release_calls == releases + 2, "destroy after release frees nothing again");

    /* destroy releases live views. */
    ctx = make_ctx(&cfg);
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK, "program");
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "run");
    releases = g_run_release_calls;
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy with live outputs");
    CHECK(g_run_release_calls == releases + 1, "destroy releases live outputs");
}

/* Device inputs compile a distinct offload_copy=0 program on first use. */
static void test_device_variant(void)
{
    reset_mock();
    ProviderConfig cfg = cfg_for(g_model, NULL);
    ProviderCtx *ctx = make_ctx(&cfg);
    int64_t shape[4] = {1, 3, 2, 2};
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK, "host program");
    ProviderTensor dev = {
        .name = "A", .ptr = (void *)(uintptr_t)0x1000, .shape = shape, .shape_len = 4, .device = 1};
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    g_compile_fail = 1; /* fails the offload_copy=0 compile */
    CHECK(provider_run(ctx, prog, &dev, 1, &out, &n_out) == NV_PROV_ERR_COMPILE,
          "device-program compile failure is NV_PROV_ERR_COMPILE");
    CHECK(g_last_oc == 0, "device program requested with offload_copy=0");
    g_compile_fail = 0;
    CHECK(provider_run(ctx, prog, &dev, 1, &out, &n_out) == NV_PROV_OK,
          "device run after a failed device compile retries");
    CHECK(g_run_seen_device == 1 && g_run_seen_ptr == dev.ptr, "device pointer passed through");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
}

static void test_fixed_batch_padding(void)
{
    reset_mock();
    ProviderConfig cfg = cfg_for(g_model, NULL);
    cfg.batch_mode = 1;
    cfg.batch_fixed = 4;
    ProviderCtx *ctx = make_ctx(&cfg);
    int64_t small[4] = {1, 3, 2, 2};
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, small, 4, 1, &prog) == NV_PROV_OK, "fixed program");
    ProviderTensor *out = NULL;
    int32_t n_out = 0;

    /* Two different per-sample sizes in a row: each padded view holds all input
     * values and zero padding. */
    float a[12], b[2 * 48];
    for (int i = 0; i < 12; i++)
        a[i] = 1.0f + (float)i;
    for (int i = 0; i < 96; i++)
        b[i] = 100.0f + (float)i;
    ProviderTensor in = {.name = "A", .ptr = a, .shape = small, .shape_len = 4};
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "pad 1->4");
    CHECK(g_run_seen_shape[0] == 4 && g_run_seen_tail == 0.0f, "padded with zeros to 4");
    int64_t larger[4] = {2, 3, 4, 4};
    in.ptr = b;
    in.shape = larger;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "pad 2->4 larger sample");
    CHECK(g_run_seen_shape[0] == 4 && g_run_seen_shape[2] == 4, "padded shape");
    const float *seen = g_run_seen_ptr;
    CHECK(seen && seen[0] == 100.0f && seen[95] == 195.0f && seen[96] == 0.0f && seen[191] == 0.0f,
          "larger padded input fully copied and zero-filled");
    CHECK(out && out[0].ptr == g_run_seen_ptr, "output view of the padded input still valid");
    CHECK(in.shape[0] == 2, "caller tensor shape untouched by padding");

    /* A smaller sample after a larger one: no stale values from the larger
     * input survive in the padded view. */
    in.ptr = a;
    in.shape = small;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "pad 1->4 after larger");
    seen = g_run_seen_ptr;
    CHECK(seen && seen[0] == 1.0f && seen[11] == 12.0f && seen[12] == 0.0f && seen[47] == 0.0f,
          "smaller padded input copied and zero-filled again");

    /* Full batch passes through unpadded. */
    float full[4 * 12] = {0};
    int64_t four[4] = {4, 3, 2, 2};
    in.ptr = full;
    in.shape = four;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "full batch");
    CHECK(g_run_seen_ptr == full, "full fixed batch passed through without a copy");

    /* Padding that cannot be represented is a run error, not an overflow. */
    int64_t huge[2] = {1, (int64_t)1 << 61};
    ProviderTensor h = {.name = "A", .ptr = a, .shape = huge, .shape_len = 2};
    int runs = g_run_calls;
    CHECK(provider_run(ctx, prog, &h, 1, &out, &n_out) == NV_PROV_ERR_RUN,
          "padded size overflow is NV_PROV_ERR_RUN");
    /* Padding whose storage cannot be allocated is a device (resource) error. */
    ProviderConfig two = cfg;
    two.batch_fixed = 2;
    ProviderCtx *c2 = make_ctx(&two);
    ProviderProgram *p2 = NULL;
    CHECK(provider_program_get(c2, small, 4, 1, &p2) == NV_PROV_OK, "fixed-2 program");
    int64_t big[2] = {1, (int64_t)1 << 59};
    h.shape = big;
    CHECK(provider_run(c2, p2, &h, 1, &out, &n_out) == NV_PROV_ERR_DEVICE,
          "unallocatable host padding is NV_PROV_ERR_DEVICE");
    CHECK(g_run_calls == runs, "unpaddable inputs never reach the backend");

    /* Device padding needs the HIP runtime; without it the run fails cleanly. */
    ProviderTensor dev = {
        .name = "A", .ptr = (void *)(uintptr_t)0x1000, .shape = small, .shape_len = 4, .device = 1};
    CHECK(provider_run(ctx, prog, &dev, 1, &out, &n_out) == NV_PROV_ERR_DEVICE,
          "device padding without HIP is NV_PROV_ERR_DEVICE");
    CHECK(g_run_calls == runs, "unpadded device input never reaches the backend");
    CHECK(provider_destroy(c2) == NV_PROV_OK, "destroy c2");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
}

/* ---- output names from the ONNX graph ------------------------------------------ */
static size_t put_varint(unsigned char *p, uint64_t v)
{
    size_t n = 0;
    do {
        unsigned char b = (unsigned char)(v & 0x7f);
        v >>= 7;
        p[n++] = (unsigned char)(b | (v ? 0x80 : 0));
    } while (v);
    return n;
}

static size_t put_bytes(unsigned char *p, uint32_t field, const void *b, size_t n)
{
    size_t k = put_varint(p, ((uint64_t)field << 3) | 2);
    k += put_varint(p + k, n);
    memcpy(p + k, b, n);
    return k + n;
}

/* ValueInfoProto{name=1}; GraphProto{output=12}; ModelProto{ir_version=1, graph=7}. */
static size_t value_info(unsigned char *p, const char *name)
{
    return put_bytes(p, 1, name, strlen(name));
}

static size_t build_model(unsigned char *buf, const char *const *outputs, int n, int extras)
{
    unsigned char graph[512], info[128];
    size_t g = 0;
    if (extras) {
        /* An input ValueInfo (field 11) precedes the outputs and is not an output. */
        size_t k = value_info(info, "images");
        g += put_bytes(graph + g, 11, info, k);
    }
    for (int i = 0; i < n; i++) {
        size_t k = outputs[i] ? value_info(info, outputs[i]) : 0;
        if (!outputs[i]) {
            /* ValueInfo with only a type (field 2), no name. */
            info[0] = 0x12;
            info[1] = 0x00;
            k = 2;
        }
        g += put_bytes(graph + g, 12, info, k);
    }
    size_t m = 0;
    m += put_varint(buf + m, (1u << 3) | 0); /* ir_version varint */
    m += put_varint(buf + m, 8);
    if (extras) {
        /* Unknown fields of the fixed64 and fixed32 wire types are skipped. */
        m += put_varint(buf + m, (90u << 3) | 1);
        memset(buf + m, 0xab, 8);
        m += 8;
        m += put_varint(buf + m, (91u << 3) | 5);
        memset(buf + m, 0xcd, 4);
        m += 4;
        m += put_varint(buf + m, (92u << 3) | 0);
        m += put_varint(buf + m, 300); /* multi-byte varint */
    }
    m += put_bytes(buf + m, 7, graph, g);
    return m;
}

static void run_names(const unsigned char *model, size_t n, int outputs, const char **names)
{
    char path[300];
    snprintf(path, sizeof path, "%s/names.onnx", g_dir);
    CHECK(write_file(path, model, n) == 0, "write model");
    ProviderConfig cfg = cfg_for(path, NULL);
    ProviderCtx *ctx = make_ctx(&cfg);
    int64_t shape[4] = {1, 3, 2, 2};
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK, "names program");
    float data[12] = {0};
    ProviderTensor in = {.name = "A", .ptr = data, .shape = shape, .shape_len = 4};
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    g_run_n_out = outputs;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "names run");
    static char kept[8][64];
    for (int i = 0; i < outputs && i < n_out; i++) {
        snprintf(kept[i], sizeof kept[i], "%s", out[i].name ? out[i].name : "");
        names[i] = kept[i];
    }
    g_run_n_out = 1;
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "names destroy");
    remove(path);
}

static void test_output_names(void)
{
    reset_mock();
    unsigned char model[1024];
    const char *names[8] = {0};

    static const char *const two[] = {"boxes", "scores"};
    size_t n = build_model(model, two, 2, 1);
    run_names(model, n, 3, names);
    CHECK(strcmp(names[0], "boxes") == 0, "output 0 named from graph.output[0]");
    CHECK(strcmp(names[1], "scores") == 0, "output 1 named from graph.output[1]");
    CHECK(strcmp(names[2], "output2") == 0, "output beyond graph.output keeps the backend name");

    /* A ValueInfo without a name keeps the backend name. */
    static const char *const unnamed[] = {NULL};
    n = build_model(model, unnamed, 1, 0);
    run_names(model, n, 1, names);
    CHECK(strcmp(names[0], "output") == 0, "nameless graph output keeps the backend name");

    /* Malformed protobufs keep backend names instead of reading out of bounds. */
    n = build_model(model, two, 2, 0);
    run_names(model, n - 3, 1, names); /* graph length runs past the end */
    CHECK(strcmp(names[0], "output") == 0, "truncated model keeps the backend name");
    unsigned char bad_wire[] = {0x0b, 0x01}; /* field 1, wire type 3 (group) */
    run_names(bad_wire, sizeof bad_wire, 1, names);
    CHECK(strcmp(names[0], "output") == 0, "unsupported wire type keeps the backend name");
    unsigned char cut_fixed64[] = {0x09, 0x01, 0x02};
    run_names(cut_fixed64, sizeof cut_fixed64, 1, names);
    CHECK(strcmp(names[0], "output") == 0, "truncated fixed64 keeps the backend name");
    unsigned char cut_fixed32[] = {0x0d, 0x01};
    run_names(cut_fixed32, sizeof cut_fixed32, 1, names);
    CHECK(strcmp(names[0], "output") == 0, "truncated fixed32 keeps the backend name");
    unsigned char cut_varint[] = {0x08, 0x80};
    run_names(cut_varint, sizeof cut_varint, 1, names);
    CHECK(strcmp(names[0], "output") == 0, "unterminated varint keeps the backend name");
    unsigned char cut_key[] = {0x80};
    run_names(cut_key, sizeof cut_key, 1, names);
    CHECK(strcmp(names[0], "output") == 0, "unterminated field key keeps the backend name");
    unsigned char no_graph[] = {0x08, 0x08};
    run_names(no_graph, sizeof no_graph, 1, names);
    CHECK(strcmp(names[0], "output") == 0, "model without a graph keeps the backend name");
    unsigned char overlong[12];
    memset(overlong, 0xff, sizeof overlong);
    run_names(overlong, sizeof overlong, 1, names);
    CHECK(strcmp(names[0], "output") == 0, "over-long varint keeps the backend name");
    run_names((const unsigned char *)"", 0, 1, names);
    CHECK(strcmp(names[0], "output") == 0, "empty model file keeps the backend name");

    /* A model removed after compile cannot be re-read; the backend name stays. */
    char path[300];
    snprintf(path, sizeof path, "%s/vanishing.onnx", g_dir);
    n = build_model(model, two, 2, 0);
    CHECK(write_file(path, model, n) == 0, "write vanishing model");
    ProviderConfig cfg = cfg_for(path, NULL);
    ProviderCtx *ctx = make_ctx(&cfg);
    int64_t shape[4] = {1, 3, 2, 2};
    ProviderProgram *prog = NULL;
    CHECK(provider_program_get(ctx, shape, 4, 1, &prog) == NV_PROV_OK, "program");
    remove(path);
    float data[12] = {0};
    ProviderTensor in = {.name = "A", .ptr = data, .shape = shape, .shape_len = 4};
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    CHECK(provider_run(ctx, prog, &in, 1, &out, &n_out) == NV_PROV_OK, "run");
    CHECK(out && strcmp(out[0].name, "output") == 0, "unreadable model keeps the backend name");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
}

/* ---- graph capture admission (mgx_api.h) ----------------------------------------- */
static void test_graph_capture_scope(void)
{
    ProviderConfig cfg = cfg_for(g_model, NULL);
    ProviderCtx *ctx = make_ctx(&cfg);
    CHECK(mgx_graph_capture_scope(NULL, 1) == NV_PROV_ERR_BAD_ARG, "NULL ctx");
    CHECK(mgx_graph_capture_scope(ctx, 2) == NV_PROV_ERR_BAD_ARG, "enabled must be 0 or 1");
    CHECK(mgx_graph_capture_scope(ctx, -1) == NV_PROV_ERR_BAD_ARG, "enabled must be 0 or 1");
    CHECK(mgx_graph_capture_scope(ctx, 1) == NV_PROV_OK, "open scope");
    CHECK(mgx_graph_capture_scope(ctx, 1) == NV_PROV_OK, "re-open while open");
    CHECK(mgx_graph_capture_scope(ctx, 0) == NV_PROV_OK, "close scope");
    CHECK(mgx_graph_capture_scope(ctx, 1) == NV_PROV_ERR_BAD_ARG, "closing admission is permanent");
    CHECK(mgx_graph_capture_scope(ctx, 0) == NV_PROV_OK, "closing again is harmless");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy");
}

/* mgx_program_run_sync: synchronous completion needs every argument and both calls. */
static int sync_ok(void *s)
{
    (void)s;
    return 0;
}

static int run_async_ok(void **out, void *prog, void *params, void *stream, const char *name)
{
    (void)prog;
    (void)params;
    (void)stream;
    (void)name;
    *out = (void *)(uintptr_t)1;
    return 0;
}

static int run_async_no_output(void **out, void *prog, void *params, void *stream, const char *name)
{
    (void)prog;
    (void)params;
    (void)stream;
    (void)name;
    *out = NULL;
    return 0;
}

static void test_run_sync_arguments(void)
{
    void *out = NULL, *p = (void *)(uintptr_t)8, *s = (void *)(uintptr_t)16;
    MgxAsyncApi api = {.run_async = run_async_ok, .synchronize = sync_ok};
    CHECK(mgx_program_run_sync(&out, p, p, s, &api) == 0 && out, "valid synchronous run");
    CHECK(mgx_program_run_sync(NULL, p, p, s, &api) != 0, "NULL output slot");
    CHECK(mgx_program_run_sync(&out, NULL, p, s, &api) != 0, "NULL program");
    CHECK(mgx_program_run_sync(&out, p, NULL, s, &api) != 0, "NULL parameters");
    CHECK(mgx_program_run_sync(&out, p, p, NULL, &api) != 0, "NULL stream");
    CHECK(mgx_program_run_sync(&out, p, p, s, NULL) != 0, "NULL API table");
    MgxAsyncApi partial = {.run_async = run_async_ok};
    CHECK(mgx_program_run_sync(&out, p, p, s, &partial) != 0, "missing synchronize");
    partial = (MgxAsyncApi){.synchronize = sync_ok};
    CHECK(mgx_program_run_sync(&out, p, p, s, &partial) != 0, "missing run_async");
    MgxAsyncApi empty = {.run_async = run_async_no_output, .synchronize = sync_ok};
    CHECK(mgx_program_run_sync(&out, p, p, s, &empty) != 0 && out == NULL,
          "a successful call without outputs is a failure");
}

int main(void)
{
    snprintf(g_dir, sizeof g_dir, "/tmp/a4-contract-XXXXXX");
    CHECK(mkdtemp(g_dir) != NULL, "mkdtemp");
    snprintf(g_model, sizeof g_model, "%s/model.onnx", g_dir);
    static const char *const one[] = {"C"};
    unsigned char model[256];
    size_t n = build_model(model, one, 1, 0);
    CHECK(write_file(g_model, model, n) == 0, "write model");
    unsetenv("HIP_LIB");
    mgx_set_api(&g_mock);

    test_introspection();
    test_create_arguments();
    test_program_get_errors();
    test_fp16_fallback_errors();
    test_probe();
    test_concurrent_program_get();
    test_int8_calibration_attach();
    test_run_arguments();
    test_run_failures_and_views();
    test_device_variant();
    test_fixed_batch_padding();
    test_output_names();
    test_graph_capture_scope();
    test_run_sync_arguments();

    CHECK(g_live_programs == 0, "every program the backend created was destroyed");
    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("all migraphx provider contract tests passed\n");
    return 0;
}
