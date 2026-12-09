/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * A4 conformance — derived from frozen provider.h + docs/research/inference/migraphx.h
 * BEFORE the impl rewrite (PR-27 follow-up). Mocks the MIGraphX C-API boundary,
 * never the provider contract.
 *
 * Contract points:
 *   - cache key is (content-hash, input-shape, batch, precision) — not path
 *   - n_inputs is tensor count, not batch; 2-input run is legal
 *   - device==0 is host staging (OK); device==1 is zero-copy passthrough
 *   - outputs live on the ctx until next run or provider_outputs_release
 *   - probe is a dry compile; unsupported ops land in error_string
 *   - dlsym names exist in migraphx.h (migraphx_parse_onnx, …)
 */
#define _POSIX_C_SOURCE 200809L
#include "mgx_api.h"
#include "provider.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef A4_MGX_HEADER
#define A4_MGX_HEADER "docs/research/inference/migraphx.h"
#endif

static const char *watched_model;
static unsigned model_reads;
FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode)
{
    if (watched_model && mode[0] == 'r' && strcmp(path, watched_model) == 0)
        model_reads++;
    return __real_fopen(path, mode);
}

static int g_parse_calls, g_compile_calls, g_load_calls, g_save_calls, g_run_calls;
static int g_parse_fail, g_compile_fail, g_save_fail;
static int g_compile_fail_unless_fp16;
static int g_compile_fail_int8;
static int g_compile_saw_fp16;
static int g_compile_saw_int8;
static ProviderPrecision g_last_precision = NV_PROV_FP32;
static int g_last_offload_copy = -1;
static char g_last_save_path[256];
static char g_err[256];

static int g_last_n_in;
static const void *g_last_ptr[8];
static int g_last_dev[8];
static int64_t g_last_batch[8];
static char g_last_name[8][64];
static const float *g_expected_host_prefix;
static size_t g_expected_host_count;
static int g_host_prefix_matches;

static int g_async_run_status;
static int g_async_sync_status;
static int g_async_run_calls;
static int g_async_sync_calls;
static void *g_async_run_stream;
static void *g_async_sync_stream;
static char g_async_name[32];

static int t_run_async(void **out, void *prog, void *params, void *stream, const char *name)
{
    (void)prog;
    (void)params;
    g_async_run_calls++;
    g_async_run_stream = stream;
    snprintf(g_async_name, sizeof g_async_name, "%s", name ? name : "");
    if (g_async_run_status == 0)
        *out = (void *)(uintptr_t)1;
    return g_async_run_status;
}

static int t_stream_synchronize(void *stream)
{
    g_async_sync_calls++;
    g_async_sync_stream = stream;
    return g_async_sync_status;
}

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (m));                          \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int t_parse(const char *p, int batch, const int64_t *shape, int32_t n_dim, void **m)
{
    (void)p;
    (void)batch;
    (void)shape;
    (void)n_dim;
    g_parse_calls++;
    if (g_parse_fail) {
        snprintf(g_err, sizeof g_err, "parse failed");
        *m = NULL;
        return -1;
    }
    *m = malloc(8);
    return *m ? 0 : -1;
}
static int t_compile(void *m, ProviderPrecision precision, int oc)
{
    (void)m;
    g_last_offload_copy = oc;
    g_last_precision = precision;
    g_compile_calls++;
    if (precision == NV_PROV_FP16)
        g_compile_saw_fp16++;
    if (precision == NV_PROV_INT8)
        g_compile_saw_int8++;
    if (g_compile_fail || (g_compile_fail_unless_fp16 && precision != NV_PROV_FP16) ||
        (g_compile_fail_int8 && precision == NV_PROV_INT8)) {
        if (precision == NV_PROV_INT8)
            snprintf(g_err, sizeof g_err, "quantize_int8 failed");
        else
            snprintf(g_err, sizeof g_err, "unsupported: NonexistentOp");
        return -1;
    }
    return 0;
}
static int t_save(void *pr, const char *path)
{
    (void)pr;
    g_save_calls++;
    snprintf(g_last_save_path, sizeof g_last_save_path, "%s", path ? path : "");
    if (g_save_fail) {
        snprintf(g_err, sizeof g_err, "save failed");
        return -1;
    }
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    fputs("mxr", f);
    fclose(f);
    return 0;
}
static int t_load(const char *path, void **pr)
{
    g_load_calls++;
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    fclose(f);
    *pr = malloc(16);
    return *pr ? 0 : -1;
}
static void t_destroy(void *o)
{
    free(o);
}
static int t_run(void *prog, const ProviderTensor *in, int32_t n_in, ProviderTensor *out,
                 int32_t *n_out, int32_t out_cap, void **keep)
{
    (void)prog;
    if (keep)
        *keep = NULL;
    g_run_calls++;
    g_last_n_in = n_in;
    if (g_expected_host_prefix && in && n_in > 0 && in[0].ptr) {
        const float *actual = in[0].ptr;
        g_host_prefix_matches = 1;
        for (size_t i = 0; i < g_expected_host_count; i++)
            if (actual[i] != g_expected_host_prefix[i])
                g_host_prefix_matches = 0;
    }
    for (int i = 0; i < n_in && i < 8; i++) {
        g_last_ptr[i] = in[i].ptr;
        g_last_dev[i] = in[i].device;
        g_last_batch[i] = (in[i].shape && in[i].shape_len > 0) ? in[i].shape[0] : -1;
        snprintf(g_last_name[i], sizeof g_last_name[i], "%s", in[i].name ? in[i].name : "");
    }
    if (!in || n_in <= 0 || !out || !n_out || out_cap < 1)
        return -1;
    *n_out = 1;
    out[0] = in[0];
    out[0].name = n_in >= 2 ? "C" : "output";
    return 0;
}
static void t_run_release(void *keep)
{
    (void)keep;
}
static const char *t_last_error(void)
{
    return g_err;
}

static MgxApi mock = {
    .parse_onnx = t_parse,
    .compile = t_compile,
    .save = t_save,
    .load = t_load,
    .destroy = t_destroy,
    .run = t_run,
    .run_release = t_run_release,
    .last_error = t_last_error,
};

static int write_bytes(const char *path, const char *s)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    fputs(s, f);
    fclose(f);
    return 0;
}

static int copy_file(const char *src, const char *dst)
{
    FILE *in = fopen(src, "rb");
    FILE *out = fopen(dst, "wb");
    if (!in || !out) {
        if (in)
            fclose(in);
        if (out)
            fclose(out);
        return -1;
    }
    char buf[4096];
    size_t n;
    int rc = 0;
    while ((n = fread(buf, 1, sizeof buf, in)) != 0)
        if (fwrite(buf, 1, n, out) != n) {
            rc = -1;
            break;
        }
    if (fclose(in) != 0 || fclose(out) != 0)
        rc = -1;
    return rc;
}

static int count_mxr(const char *dir)
{
    DIR *d = opendir(dir);
    if (!d)
        return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        size_t L = strlen(e->d_name);
        if (L > 4 && strcmp(e->d_name + L - 4, ".mxr") == 0)
            n++;
    }
    closedir(d);
    return n;
}

static int table_has(const char *const *syms, size_t n, const char *want)
{
    for (size_t i = 0; i < n; i++)
        if (syms[i] && strcmp(syms[i], want) == 0)
            return 1;
    return 0;
}

static void test_async_completion_contract(void)
{
    MgxAsyncApi api = {.run_async = t_run_async, .synchronize = t_stream_synchronize};
    void *stream = (void *)(uintptr_t)0x5678;
    void *out = NULL;
    g_async_run_status = 0;
    g_async_sync_status = 0;
    g_async_run_calls = 0;
    g_async_sync_calls = 0;
    g_async_run_stream = NULL;
    g_async_sync_stream = NULL;
    CHECK(mgx_program_run_sync(&out, (void *)(uintptr_t)0x1234, (void *)(uintptr_t)0x2345, stream,
                               &api) == 0,
          "async run and same-stream wait succeed");
    CHECK(out == (void *)(uintptr_t)1, "async output returned after completion");
    CHECK(g_async_run_calls == 1 && g_async_sync_calls == 1, "one async run and one wait");
    CHECK(g_async_run_stream == stream && g_async_sync_stream == stream,
          "async run and wait use the identical stream");
    CHECK(strcmp(g_async_name, "ihipStream_t") == 0, "deployed HIP stream selector");

    out = (void *)(uintptr_t)1;
    g_async_run_status = 7;
    CHECK(mgx_program_run_sync(&out, (void *)(uintptr_t)0x1234, (void *)(uintptr_t)0x2345, stream,
                               &api) == 7,
          "async invocation failure propagates");
    CHECK(out == NULL && g_async_sync_calls == 1, "failed invocation has no output or wait");

    g_async_run_status = 0;
    g_async_sync_status = 9;
    CHECK(mgx_program_run_sync(&out, (void *)(uintptr_t)0x1234, (void *)(uintptr_t)0x2345, stream,
                               &api) == 9,
          "same-stream wait failure propagates");
    CHECK(g_async_sync_calls == 2, "successful invocation waits once");
}

static void test_dlsym_names(void)
{
    size_t n = 0;
    const char *const *syms = mgx_required_symbols(&n);
    CHECK(syms && n >= 8, "required-symbol table");
    CHECK(table_has(syms, n, "migraphx_parse_onnx"), "parse_onnx name");
    CHECK(table_has(syms, n, "migraphx_program_compile"), "program_compile name");
    CHECK(table_has(syms, n, "migraphx_save"), "save name");
    CHECK(table_has(syms, n, "migraphx_load"), "load name");
    CHECK(table_has(syms, n, "migraphx_program_destroy"), "program_destroy name");
    CHECK(table_has(syms, n, "migraphx_program_run"), "program_run name");
    CHECK(table_has(syms, n, "migraphx_program_run_async"), "program_run_async name");
    CHECK(table_has(syms, n, "migraphx_quantize_fp16"), "quantize_fp16 name");
    CHECK(table_has(syms, n, "migraphx_quantize_int8"), "quantize_int8 name");
    CHECK(table_has(syms, n, "migraphx_quantize_int8_options_create"), "int8 options create");
    CHECK(!table_has(syms, n, "migraphx_module_parse_onnx"), "no module_parse_onnx");
    CHECK(!table_has(syms, n, "migraphx_compile"), "no bare migraphx_compile");
    CHECK(!table_has(syms, n, "migraphx_module_save"), "no module_save");
    CHECK(!table_has(syms, n, "migraphx_module_load"), "no module_load");
    CHECK(!table_has(syms, n, "migraphx_module_destroy"), "no module_destroy");

    FILE *h = fopen(A4_MGX_HEADER, "r");
    CHECK(h != NULL, "open migraphx.h");
    if (!h)
        return;
    if (fseek(h, 0, SEEK_END) != 0) {
        fclose(h);
        CHECK(0, "seek migraphx.h");
        return;
    }
    long sz = ftell(h);
    rewind(h);
    CHECK(sz > 0, "migraphx.h size");
    char *buf = malloc((size_t)sz + 1);
    CHECK(buf != NULL, "header buf");
    if (!buf) {
        fclose(h);
        return;
    }
    size_t got = fread(buf, 1, (size_t)sz, h);
    fclose(h);
    buf[got] = 0;
    for (size_t i = 0; i < n; i++) {
        CHECK(strstr(buf, syms[i]) != NULL, "symbol present in migraphx.h");
        if (!strstr(buf, syms[i]))
            fprintf(stderr, "  missing %s\n", syms[i]);
    }
    free(buf);
}

static ProviderConfig base_cfg(const char *model, const char *cache)
{
    ProviderConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.model_path = model;
    cfg.cache_dir = cache;
    cfg.precision = NV_PROV_FP16;
    cfg.batch_mode = 0;
    cfg.batch_fixed = 0;
    return cfg;
}

static void test_lifecycle_and_cache(const char *model, const char *model2, const char *cache)
{
    ProviderConfig cfg = base_cfg(model, cache);
    ProviderCtx *ctx = NULL;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK, "create");
    CHECK(ctx != NULL, "ctx");
    CHECK(provider_create(&cfg, NV_PROV_TENSORRT, &ctx) == NV_PROV_ERR_UNSUPPORTED, "TRT reject");
    CHECK(provider_api_version() == NV_PROVIDER_API_VERSION, "version");
    CHECK(strcmp(provider_status_string(NV_PROV_ERR_COMPILE), "compile error") == 0, "status str");

    int64_t shape[3] = {3, 640, 640};
    ProviderProgram *p1 = NULL, *p2 = NULL, *p8 = NULL;
    CHECK(provider_program_get(ctx, shape, 3, 1, &p1) == NV_PROV_OK && p1, "get b1");
    CHECK(g_parse_calls == 1 && g_compile_calls == 1, "compiled on miss");
    CHECK(g_last_offload_copy == 1, "host program_get offload_copy=1");
    CHECK(provider_program_get(ctx, shape, 3, 1, &p2) == NV_PROV_OK && p1 == p2, "in-memory hit");
    CHECK(g_compile_calls == 1, "no recompile on hit");
    CHECK(provider_program_get(ctx, shape, 3, 8, &p8) == NV_PROV_OK && p8 && p8 != p1,
          "b8 distinct");
    CHECK(g_compile_calls == 2, "b8 compiled");
    CHECK(count_mxr(cache) >= 1, ".mxr persisted");

    /* Same bytes at a different path must hit the disk cache (key has no path). */
    int parse_before_alias = g_parse_calls, compile_before_alias = g_compile_calls;
    ProviderConfig cfg_alias = base_cfg(model2, cache);
    ProviderCtx *alias = NULL;
    CHECK(provider_create(&cfg_alias, NV_PROV_MIGRAPHX, &alias) == NV_PROV_OK, "alias create");
    ProviderProgram *pa = NULL;
    CHECK(provider_program_get(alias, shape, 3, 1, &pa) == NV_PROV_OK && pa, "alias get");
    CHECK(g_parse_calls == parse_before_alias, "path-alias no parse");
    CHECK(g_compile_calls == compile_before_alias, "path-alias no compile");

    /* T2 pad-to-fixed: statuses checked; variants collapse. */
    ProviderCtx *fx = NULL;
    ProviderConfig cfg2 = cfg;
    cfg2.batch_mode = 1;
    cfg2.batch_fixed = 4;
    CHECK(provider_create(&cfg2, NV_PROV_MIGRAPHX, &fx) == NV_PROV_OK, "pad create");
    ProviderProgram *fa = NULL, *fb = NULL;
    CHECK(provider_program_get(fx, shape, 3, 1, &fa) == NV_PROV_OK && fa, "pad get 1");
    CHECK(provider_program_get(fx, shape, 3, 4, &fb) == NV_PROV_OK && fb, "pad get 4");
    CHECK(fa == fb, "pad policy reuses fixed-batch program");

    /* T3 persistence: snapshot around a fresh ctx. */
    int parse0 = g_parse_calls, compile0 = g_compile_calls, load0 = g_load_calls;
    ProviderCtx *ctx3 = NULL;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx3) == NV_PROV_OK, "ctx3 create");
    ProviderProgram *p3 = NULL;
    CHECK(provider_program_get(ctx3, shape, 3, 1, &p3) == NV_PROV_OK && p3, "ctx3 get");
    CHECK(g_load_calls == load0 + 1, "disk load on fresh ctx");
    CHECK(g_parse_calls == parse0, "no parse on disk hit");
    CHECK(g_compile_calls == compile0, "no compile on disk hit");

    CHECK(provider_destroy(ctx) == NV_PROV_OK, "destroy ctx");
    CHECK(provider_destroy(fx) == NV_PROV_OK, "destroy fx");
    CHECK(provider_destroy(ctx3) == NV_PROV_OK, "destroy ctx3");
    CHECK(provider_destroy(alias) == NV_PROV_OK, "destroy alias");
    CHECK(provider_destroy(NULL) == NV_PROV_ERR_BAD_ARG, "null destroy");
}

static void test_content_replacement(const char *cache)
{
    char path[512];
    snprintf(path, sizeof path, "%s/replaced.onnx", cache);
    CHECK(write_bytes(path, "first-model-content") == 0, "write replaceable model");
    ProviderConfig cfg = base_cfg(path, cache);
    ProviderCtx *ctx = NULL;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK, "replacement create");
    int64_t shape[3] = {3, 8, 8};
    ProviderProgram *p = NULL;
    CHECK(provider_program_get(ctx, shape, 3, 1, &p) == NV_PROV_OK, "replacement first get");
    char first_key[256];
    snprintf(first_key, sizeof first_key, "%s", g_last_save_path);
    CHECK(write_bytes(path, "second-model-content") == 0, "replace model content");
    CHECK(provider_program_get(ctx, shape, 3, 1, &p) == NV_PROV_OK,
          "replacement cold get with identical shape and batch");
    CHECK(strcmp(first_key, g_last_save_path) != 0,
          "cold resolution validates replaced model content");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "replacement destroy");
}

static void test_run_host_device_two_input(const char *model, const char *cache)
{
    ProviderConfig cfg = base_cfg(model, cache);
    cfg.precision = NV_PROV_FP32;
    ProviderCtx *a = NULL, *b = NULL;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &a) == NV_PROV_OK, "run create a");
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &b) == NV_PROV_OK, "run create b");
    int64_t shape[3] = {3, 8, 8};
    ProviderProgram *pa = NULL, *pb = NULL;
    CHECK(provider_program_get(a, shape, 3, 1, &pa) == NV_PROV_OK, "run get a");
    CHECK(provider_program_get(b, shape, 3, 1, &pb) == NV_PROV_OK, "run get b");

    int64_t nchw[4] = {1, 3, 8, 8};
    const int64_t st[4] = {192, 64, 8, 1};
    char hostA[192 * 4];
    char hostB[192 * 4];
    ProviderTensor inA = {
        .name = "A", .ptr = hostA, .shape = nchw, .shape_len = 4, .strides = st, .device = 0};
    ProviderTensor inB = {
        .name = "B", .ptr = hostB, .shape = nchw, .shape_len = 4, .strides = st, .device = 0};
    ProviderTensor pair[2] = {inA, inB};
    ProviderTensor *outA = NULL;
    int32_t n_out = 0;
    CHECK(provider_run(a, pa, pair, 2, &outA, &n_out) == NV_PROV_OK, "2-input run");
    CHECK(g_run_calls >= 1, "run reached mock");
    CHECK(n_out == 1, "tiny-add shaped n_out");
    CHECK(g_last_n_in == 2, "n_inputs is tensor count");
    CHECK(g_last_ptr[0] == hostA && g_last_ptr[1] == hostB, "input ptrs passed through");
    CHECK(g_last_dev[0] == 0 && g_last_dev[1] == 0, "host tensors accepted");
    CHECK(outA && outA[0].name && strcmp(outA[0].name, "C") == 0, "output name C");
    int before_mismatch = g_run_calls;
    int64_t wrong_batch[4] = {2, 3, 8, 8};
    ProviderTensor mismatch = inA;
    mismatch.shape = wrong_batch;
    CHECK(provider_run(a, pa, &mismatch, 1, &outA, &n_out) == NV_PROV_ERR_BAD_ARG,
          "compile-per-batch program rejects another host batch");
    CHECK(g_run_calls == before_mismatch, "batch mismatch never reaches backend");

    /* Two ctxs must not share a process-lifetime output slot. */
    ProviderTensor *outB = NULL;
    CHECK(provider_run(b, pb, &inB, 1, &outB, &n_out) == NV_PROV_OK, "ctx B run");
    CHECK(outA && outB && outA != outB, "per-ctx output blocks");
    CHECK(outA[0].name && strcmp(outA[0].name, "C") == 0, "ctx A view not clobbered");
    CHECK(outB[0].ptr == hostB, "ctx B view independent");

    /* Host is OK (frozen header device==0 ⇒ staging). Device ptrs pass through.
     * Device inputs compile a distinct offload_copy=0 program so host/device
     * cache entries cannot clobber. */
    int compile_host = g_compile_calls;
    CHECK(g_last_offload_copy == 1, "host compile used offload_copy=1");
    ProviderTensor dev = inA;
    dev.device = 1;
    dev.ptr = (void *)(uintptr_t)0x1000;
    ProviderTensor *outD = NULL;
    CHECK(provider_run(a, pa, &dev, 1, &outD, &n_out) == NV_PROV_OK, "device run");
    CHECK(g_last_dev[0] == 1, "device flag forwarded");
    CHECK(g_last_ptr[0] == (void *)(uintptr_t)0x1000, "device ptr forwarded");
    CHECK(g_compile_calls == compile_host + 1, "device compile on miss");
    CHECK(g_last_offload_copy == 0, "device compile offload_copy=0");
    CHECK(outD && n_out == 1 && strcmp(outD[0].name, "C") == 0,
          "successful output-name recovery returns the real ONNX name");
    CHECK(model_reads > 0, "file observer sees cold model reads");
    unsigned reads_warm = model_reads;
    CHECK(provider_run(a, pa, &dev, 1, &outD, &n_out) == NV_PROV_OK, "device run hit");
    CHECK(g_compile_calls == compile_host + 1, "device in-memory hit");
    CHECK(model_reads == reads_warm,
          "warmed device run performs no model-file reads for identity or output names");
    CHECK(outD && n_out == 1 && strcmp(outD[0].name, "C") == 0,
          "cached output name remains valid after the warmed run");
    CHECK(strstr(g_last_save_path, "oc0") != NULL, "device cache key includes oc0");

    /* Second run without release replaces the view (header: valid until next run). */
    ProviderTensor *again = NULL;
    CHECK(provider_run(a, pa, &inA, 1, &again, &n_out) == NV_PROV_OK, "second run");
    CHECK(again != NULL, "second run view");
    CHECK(provider_outputs_release(a, again) == NV_PROV_OK, "release");
    CHECK(provider_outputs_release(a, NULL) == NV_PROV_OK, "release null ok");

    CHECK(provider_destroy(a) == NV_PROV_OK, "destroy a");
    CHECK(provider_destroy(b) == NV_PROV_OK, "destroy b");
}

static void test_pad_at_run(const char *model, const char *cache)
{
    ProviderConfig cfg = base_cfg(model, cache);
    cfg.precision = NV_PROV_FP32;
    cfg.batch_mode = 1;
    cfg.batch_fixed = 4;
    ProviderCtx *ctx = NULL;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK, "pad-run create");
    int64_t shape[3] = {3, 8, 8};
    ProviderProgram *p = NULL;
    CHECK(provider_program_get(ctx, shape, 3, 1, &p) == NV_PROV_OK, "pad-run get");
    int64_t nchw[4] = {1, 3, 8, 8};
    float buf[1 * 3 * 8 * 8];
    memset(buf, 0, sizeof buf);
    ProviderTensor in = {
        .name = "A", .ptr = buf, .shape = nchw, .shape_len = 4, .strides = NULL, .device = 0};
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    CHECK(provider_run(ctx, p, &in, 1, &out, &n_out) == NV_PROV_OK, "pad-run");
    CHECK(g_last_batch[0] == 4, "run pads to batch_fixed");
    /* The provider contract keeps output views alive until the next run or
     * release. An identity model may return a view of its padded input. */
    CHECK(out && out[0].ptr, "padded output view exists");
    if (out && out[0].ptr) {
        const float *values = out[0].ptr;
        CHECK(values[0] == 0.f && values[191] == 0.f && values[192] == 0.f,
              "padded output remains readable after run");
    }
    int runs_before = g_run_calls;
    int64_t oversized[4] = {5, 3, 8, 8};
    in.shape = oversized;
    CHECK(provider_run(ctx, p, &in, 1, &out, &n_out) == NV_PROV_ERR_BAD_ARG,
          "larger host batch cannot run against fixed-batch program");
    CHECK(g_run_calls == runs_before, "oversized host batch never reaches backend");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "pad-run destroy");
}

/* ProviderTensor has no dtype field; nvinfer supplies host float32 tensors
 * even when the compiled model uses FP16 internally. Fixed-batch padding
 * must copy the entire host payload. Non-contiguous strides are unsupported
 * by the current MIGraphX argument builder and must fail before execution. */
static void test_fp16_host_padding_and_strides(const char *model, const char *cache)
{
    ProviderConfig cfg = base_cfg(model, cache);
    cfg.precision = NV_PROV_FP16;
    cfg.batch_mode = 1;
    cfg.batch_fixed = 2;
    ProviderCtx *ctx = NULL;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK, "FP16 host create");
    int64_t shape[3] = {3, 2, 2};
    ProviderProgram *p = NULL;
    CHECK(provider_program_get(ctx, shape, 3, 1, &p) == NV_PROV_OK && p,
          "FP16 host fixed-batch program");
    int64_t dims[4] = {1, 3, 2, 2};
    float pixels[12];
    for (int i = 0; i < 12; i++)
        pixels[i] = (float)(i + 1);
    ProviderTensor in = {.name = "A", .ptr = pixels, .shape = dims, .shape_len = 4, .device = 0};
    g_expected_host_prefix = pixels;
    g_expected_host_count = 12;
    g_host_prefix_matches = 0;
    ProviderTensor *out = NULL;
    int32_t n_out = 0;
    CHECK(provider_run(ctx, p, &in, 1, &out, &n_out) == NV_PROV_OK, "FP16 host padded run");
    CHECK(g_last_batch[0] == 2 && g_host_prefix_matches,
          "all float32 input values survive FP16 fixed-batch padding");
    CHECK(out && out[0].ptr, "FP16 padded output view exists");
    if (out && out[0].ptr) {
        const float *values = out[0].ptr;
        CHECK(values[0] == 1.f && values[11] == 12.f && values[12] == 0.f && values[23] == 0.f,
              "FP16 host output view retains float32 input and zero padding");
    }
    g_expected_host_prefix = NULL;
    g_expected_host_count = 0;

    int before = g_run_calls;
    int64_t too_many[4] = {3, 3, 2, 2};
    in.shape = too_many;
    CHECK(provider_run(ctx, p, &in, 1, &out, &n_out) == NV_PROV_ERR_BAD_ARG,
          "fixed-batch input larger than compiled batch rejected");
    CHECK(g_run_calls == before, "oversized batch never reaches MIGraphX");
    in.shape = dims;

    int64_t noncontig[4] = {24, 8, 4, 1};
    in.strides = noncontig;
    CHECK(provider_run(ctx, p, &in, 1, &out, &n_out) == NV_PROV_ERR_BAD_ARG,
          "non-contiguous host tensor rejected");
    CHECK(g_run_calls == before, "non-contiguous input never reaches MIGraphX");
    in.strides = NULL;
    int64_t overflow_shape[2] = {INT64_MAX, INT64_MAX};
    in.shape = overflow_shape;
    in.shape_len = 2;
    CHECK(provider_run(ctx, p, &in, 1, &out, &n_out) == NV_PROV_ERR_BAD_ARG,
          "overflowing host tensor extent rejected before allocation");
    CHECK(g_run_calls == before, "overflowing input never reaches MIGraphX");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "FP16 host destroy");
}

static void test_errors(const char *model, const char *cache)
{
    ProviderConfig cfg = base_cfg(model, cache);
    cfg.cache_dir = cache;
    ProviderCtx *ctx = NULL;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK, "err create");

    g_parse_fail = 1;
    CHECK(provider_probe(ctx, model) == NV_PROV_ERR_MODEL, "probe parse fail");
    CHECK(strstr(provider_error_string(ctx), "parse"), "probe parse string");
    g_parse_fail = 0;

    g_compile_fail = 1;
    CHECK(provider_probe(ctx, model) == NV_PROV_ERR_MODEL, "probe compile → MODEL");
    CHECK(strstr(provider_error_string(ctx), "NonexistentOp"), "probe lists unsupported op");

    int64_t shape[3] = {3, 640, 640};
    ProviderProgram *p = NULL;
    CHECK(provider_program_get(ctx, shape, 3, 1, &p) == NV_PROV_ERR_COMPILE, "get compile fail");
    g_compile_fail = 0;

    g_save_fail = 1;
    CHECK(provider_program_get(ctx, shape, 3, 2, &p) == NV_PROV_ERR_CACHE, "save fail is CACHE");
    g_save_fail = 0;

    CHECK(provider_program_get(ctx, NULL, 3, 1, &p) == NV_PROV_ERR_BAD_ARG, "null shape");
    CHECK(provider_program_get(ctx, shape, 0, 1, &p) == NV_PROV_ERR_BAD_ARG, "zero shape_len");
    CHECK(provider_destroy(ctx) == NV_PROV_OK, "err destroy");

    ProviderConfig i8 = cfg;
    i8.precision = NV_PROV_INT8;
    ProviderCtx *c8 = NULL;
    g_compile_saw_int8 = 0;
    CHECK(provider_create(&i8, NV_PROV_MIGRAPHX, &c8) == NV_PROV_OK, "INT8 create");
    CHECK(provider_program_get(c8, shape, 3, 1, &p) == NV_PROV_OK && p, "INT8 get");
    CHECK(g_compile_saw_int8 >= 1, "INT8 compile requested");
    CHECK(g_last_precision == NV_PROV_INT8, "compile precision INT8");
    CHECK(strstr(g_last_save_path, "int8") != NULL, "INT8 cache key has int8");
    CHECK(provider_destroy(c8) == NV_PROV_OK, "INT8 destroy");

    g_compile_fail_int8 = 1;
    g_compile_saw_int8 = 0;
    ProviderCtx *c8f = NULL;
    CHECK(provider_create(&i8, NV_PROV_MIGRAPHX, &c8f) == NV_PROV_OK, "INT8 fail create");
    CHECK(provider_program_get(c8f, shape, 3, 5, &p) == NV_PROV_ERR_COMPILE,
          "INT8 compile fail without fallback");
    CHECK(strstr(provider_error_string(c8f), "int8") != NULL, "INT8 fail names int8");
    CHECK(provider_destroy(c8f) == NV_PROV_OK, "INT8 fail destroy");

    i8.enable_fp16_fallback = 1;
    g_compile_saw_fp16 = 0;
    g_compile_saw_int8 = 0;
    ProviderCtx *c8b = NULL;
    CHECK(provider_create(&i8, NV_PROV_MIGRAPHX, &c8b) == NV_PROV_OK, "INT8 fallback create");
    CHECK(provider_program_get(c8b, shape, 3, 6, &p) == NV_PROV_OK, "INT8 fallback get");
    CHECK(g_compile_saw_int8 >= 1, "fallback tried INT8 first");
    CHECK(g_compile_saw_fp16 >= 1, "fallback compiled fp16");
    CHECK(strstr(g_last_save_path, "int8") == NULL, "fallback must not claim INT8 cache key");
    CHECK(strstr(g_last_save_path, "fp16") != NULL, "fallback cache key is fp16");
    CHECK(provider_destroy(c8b) == NV_PROV_OK, "INT8 fallback destroy");
    g_compile_fail_int8 = 0;
    i8.enable_fp16_fallback = 0;

    ProviderConfig bad = cfg;
    bad.reserved[0] = 1;
    CHECK(provider_create(&bad, NV_PROV_MIGRAPHX, &c8) == NV_PROV_ERR_BAD_ARG, "reserved");

    /* fp16 fallback: FP32 compile fails, retry with fp16 succeeds. */
    g_compile_fail_unless_fp16 = 1;
    g_compile_saw_fp16 = 0;
    ProviderConfig fb = cfg;
    fb.precision = NV_PROV_FP32;
    fb.enable_fp16_fallback = 1;
    ProviderCtx *cfb = NULL;
    CHECK(provider_create(&fb, NV_PROV_MIGRAPHX, &cfb) == NV_PROV_OK, "fallback create");
    CHECK(provider_program_get(cfb, shape, 3, 1, &p) == NV_PROV_OK, "fallback get");
    CHECK(g_compile_saw_fp16 >= 1, "fallback compiled fp16");
    CHECK(provider_destroy(cfb) == NV_PROV_OK, "fallback destroy");

    g_compile_fail_unless_fp16 = 1;
    fb.enable_fp16_fallback = 0;
    ProviderCtx *cnf = NULL;
    CHECK(provider_create(&fb, NV_PROV_MIGRAPHX, &cnf) == NV_PROV_OK, "no-fb create");
    CHECK(provider_program_get(cnf, shape, 3, 3, &p) == NV_PROV_ERR_COMPILE,
          "no fallback → COMPILE");
    CHECK(provider_destroy(cnf) == NV_PROV_OK, "no-fb destroy");
    g_compile_fail_unless_fp16 = 0;
}

int main(void)
{
    char tdir[] = "/tmp/a4-XXXXXX";
    CHECK(mkdtemp(tdir) != NULL, "mkdtemp");
    char model[256], model2[256], cache[256];
    snprintf(model, sizeof model, "%s/model.onnx", tdir);
    snprintf(model2, sizeof model2, "%s/other.onnx", tdir);
    snprintf(cache, sizeof cache, "%s/cache", tdir);
    CHECK(mkdir(cache, 0755) == 0, "mkdir cache");
    CHECK(copy_file(A4_REPO_ROOT "/tests/models/tiny_add.onnx", model) == 0,
          "copy valid model fixture");
    CHECK(copy_file(A4_REPO_ROOT "/tests/models/tiny_add.onnx", model2) == 0,
          "copy valid alias fixture");
    watched_model = model;

    mgx_set_api(&mock);
    char cache_err[256];
    snprintf(cache_err, sizeof cache_err, "%s/err", tdir);
    CHECK(mkdir(cache_err, 0755) == 0, "mkdir err cache");

    test_dlsym_names();
    test_async_completion_contract();
    test_lifecycle_and_cache(model, model2, cache);
    test_content_replacement(cache);
    test_run_host_device_two_input(model, cache);
    test_pad_at_run(model, cache);
    test_fp16_host_padding_and_strides(model, cache);
    test_errors(model, cache_err);

    if (g_fail) {
        fprintf(stderr, "\n%d FAILURES\n", g_fail);
        return 1;
    }
    printf("all migraphx provider conformance tests passed\n");
    return 0;
}
