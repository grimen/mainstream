// SPDX-License-Identifier: Apache-2.0
// A4 conformance: cache keys, batch policy, mock-boundary behaviors, error paths.
#include "provider.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
extern void mgx_set_api(const void *api_table);  // test seam

static int g_parse_calls, g_compile_calls, g_load_calls, g_save_calls;
static int g_parse_fail;
typedef struct {
    int (*parse_onnx)(const char *, void **);
    int (*compile)(void *, int, int, void **);
    int (*save)(void *, const char *);
    int (*load)(const char *, void **);
    void (*destroy)(void *);
} API;
static int t_parse(const char *p, void **m)
{
    (void)p;
    g_parse_calls++;
    *m = g_parse_fail ? NULL : malloc(8);
    return g_parse_fail;
}
static int t_compile(void *m, int fp16, int oc, void **pr)
{
    (void)m;
    (void)fp16;
    (void)oc;
    g_compile_calls++;
    *pr = malloc(16);
    return 0;
}
static int t_save(void *pr, const char *path)
{
    (void)pr;
    g_save_calls++;
    FILE *f = fopen(path, "w");
    if (f)
        fputs("mxr", f), fclose(f);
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
    return 0;
}
static void t_destroy(void *o)
{
    free(o);
}
static API mock = {t_parse, t_compile, t_save, t_load, t_destroy};

static int fails = 0;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %d: %s\n", __LINE__, m);                                         \
            fails++;                                                                               \
        }                                                                                          \
    } while (0)
#define MODEL "/tmp/a4-model.onnx"

int main(void)
{
    FILE *f = fopen(MODEL, "w");
    fputs("fake-onnx-bytes", f);
    fclose(f);
    system("rm -rf /tmp/a4-cache");
    mkdir("/tmp/a4-cache", 0755);
    mgx_set_api(&mock);

    ProviderConfig cfg = {.model_path = MODEL,
                          .cache_dir = "/tmp/a4-cache",
                          .precision = NV_PROV_FP16,
                          .batch_mode = 0,
                          .batch_fixed = 0,
                          .gpu_id = 0,
                          .enable_fp16_fallback = 0};
    ProviderCtx *ctx = NULL;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK, "create");
    CHECK(provider_create(&cfg, NV_PROV_TENSORRT, &ctx) == NV_PROV_ERR_UNSUPPORTED,
          "TRT hook rejects");
    CHECK(provider_api_version() == NV_PROVIDER_API_VERSION, "version");

    int64_t shape[4] = {3, 640, 640, 0};
    ProviderProgram *p1 = NULL, *p2 = NULL, *p8 = NULL;
    /* T1 compile-on-miss + cache-key separation by batch */
    CHECK(provider_program_get(ctx, shape, 4, 1, &p1) == NV_PROV_OK, "get b1");
    CHECK(g_parse_calls == 1 && g_compile_calls == 1, "compiled on miss");
    CHECK(provider_program_get(ctx, shape, 4, 1, &p2) == NV_PROV_OK && p1 == p2, "in-memory hit");
    CHECK(g_compile_calls == 1, "no recompile on hit");
    CHECK(provider_program_get(ctx, shape, 4, 8, &p8) == NV_PROV_OK && p8 != p1,
          "b8 distinct program");
    CHECK(g_compile_calls == 2, "b8 compiled");

    /* T2 pad-to-fixed batch policy collapses variants */
    ProviderCtx *fx = NULL;
    ProviderConfig cfg2 = cfg;
    cfg2.batch_mode = 1;
    cfg2.batch_fixed = 4;
    provider_create(&cfg2, NV_PROV_MIGRAPHX, &fx);
    ProviderProgram *fa = NULL, *fb = NULL;
    provider_program_get(fx, shape, 4, 1, &fa);
    provider_program_get(fx, shape, 4, 4, &fb);
    CHECK(fa == fb, "pad policy reuses fixed-batch program");

    /* T3 persistence: fresh ctx loads .mxr instead of compiling */
    ProviderCtx *ctx3 = NULL;
    provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx3);
    ProviderProgram *p3 = NULL;
    CHECK(provider_program_get(ctx3, shape, 4, 1, &p3) == NV_PROV_OK, "third ctx b1");
    CHECK(g_load_calls >= 1, "cache-dir load attempted");
    CHECK(g_parse_calls == 3, "no parse when cache hit (ctx1 b1+b8, fx b4 = 3)");

    /* T4 run: device tensors, batch bound */
    int64_t sh[4] = {1, 3, 640, 640};
    const int64_t st[4] = {1, 1, 1, 1};
    ProviderTensor in = {.name = "images",
                         .ptr = (void *)0x1000,
                         .shape = sh,
                         .shape_len = 4,
                         .strides = st,
                         .device = 1};
    ProviderTensor *outs = NULL;
    int32_t n_out = 0;
    CHECK(provider_run(ctx, p1, &in, 1, &outs, &n_out) == NV_PROV_OK && n_out == 1, "run");
    ProviderTensor host_in = in;
    host_in.device = 0;
    CHECK(provider_run(ctx, p1, &host_in, 1, &outs, &n_out) == NV_PROV_ERR_RUN,
          "host tensor rejected");

    /* T5 probe + error mapping */
    g_parse_fail = 1;
    CHECK(provider_probe(ctx, MODEL) == NV_PROV_ERR_MODEL, "probe fail");
    CHECK(strstr(provider_error_string(ctx), "parse"), "error string set");
    g_parse_fail = 0;
    CHECK(provider_program_get(ctx, NULL, 4, 1, &p3) == NV_PROV_ERR_BAD_ARG, "null shape");

    provider_destroy(ctx);
    provider_destroy(fx);
    provider_destroy(ctx3);
    CHECK(provider_destroy(NULL) == NV_PROV_ERR_BAD_ARG, "null ctx");
    if (fails) {
        fprintf(stderr, "\n%d FAILURES\n", fails);
        return 1;
    }
    printf("all migraphx provider conformance tests passed\n");
    return 0;
}
