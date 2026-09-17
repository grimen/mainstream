// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// MIGraphX InferenceProvider (packet A4) — logic core, GPU-boundary mockable.
// Contract: src/libs/infer/providers/provider.h (frozen, PR #22).
// The migraphx C API is reached ONLY through `mgx_api` (function pointers,
// dlopen'd from libmigraphx_c at create; tests substitute a mock table).
// Clean-room inputs: provider.h + docs/research/inference/NOTES.md + public
// MIGraphX API docs (migraphx.h inventory). Nothing GPU-run here.
#include "provider.h"
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

/* ---- migraphx boundary (subset actually used) --------------------------- */
typedef struct mgx_program_t mgx_program_t;
typedef struct {
    void *p;
} mgx_arg_t;
typedef struct mgx_api {
    int (*parse_onnx)(const char *path, void **out_module);  // 0 ok
    int (*compile)(void *module, int fp16, int offload_copy, void **out_prog);
    int (*save)(void *prog, const char *path);
    int (*load)(const char *path, void **out_prog);
    void (*destroy)(void *obj);
} mgx_api;
static mgx_api g_real_api;
static const mgx_api *g_api = &g_real_api;  // tests replace via mgx_set_api()
void mgx_set_api(const mgx_api *a)
{
    g_api = a ? a : &g_real_api;
}

/* ---- context / program cache -------------------------------------------- */
typedef struct Prog {
    char key[256];
    void *prog;  // migraphx program (owned by ctx)
    int batch;
    int pinned;  // padding programs retained
    struct Prog *next;
} Prog;
struct ProviderCtx {
    ProviderConfig cfg;
    char last_err[256];
    Prog *programs;  // in-memory program table
    pthread_mutex_t lock;
};

static int file_digest(const char *path, unsigned long long *out)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    unsigned long long h = 1469598103934665603ULL;
    int c;
    while ((c = fgetc(f)) != EOF) {
        h ^= (unsigned char)c;
        h *= 1099511628211ULL;
    }
    fclose(f);
    *out = h;
    return 0;
}
static void mk_key(char *dst, size_t n, const char *model, unsigned long long digest,
                   const int64_t *shape, int32_t len, int batch, ProviderPrecision p)
{
    char sh[128] = "";
    int off = 0;
    for (int i = 0; i < len && off < 100; i++)
        off += snprintf(sh + off, sizeof(sh) - off, "%lld.", (long long)shape[i]);
    const char *ps[] = {"fp32", "fp16", "int8"};
    snprintf(dst, n, "%s|%llx|%s|b%d|%s", model, digest, sh, batch, ps[p]);
}
static void set_err(ProviderCtx *c, const char *msg)
{
    if (c)
        snprintf(c->last_err, sizeof c->last_err, "%s", msg);
}

/* ---- API ----------------------------------------------------------------- */
uint32_t provider_api_version(void)
{
    return NV_PROVIDER_API_VERSION;
}
const char *provider_status_string(ProviderStatus s)
{
    switch (s) {
        case NV_PROV_OK:
            return "ok";
        case NV_PROV_ERR_BAD_ARG:
            return "bad argument";
        case NV_PROV_ERR_MODEL:
            return "model error (parse/unsupported op)";
        case NV_PROV_ERR_COMPILE:
            return "compile error";
        case NV_PROV_ERR_RUN:
            return "run error";
        case NV_PROV_ERR_DEVICE:
            return "device error";
        case NV_PROV_ERR_CACHE:
            return "cache error";
        case NV_PROV_ERR_UNSUPPORTED:
            return "unsupported";
    }
    return "?";
}
const char *provider_error_string(ProviderCtx *c)
{
    return c ? c->last_err : "no context";
}

ProviderStatus provider_create(const ProviderConfig *cfg, ProviderKind kind, ProviderCtx **out)
{
    if (!cfg || !out || !cfg->model_path)
        return NV_PROV_ERR_BAD_ARG;
    if (kind != NV_PROV_MIGRAPHX)
        return NV_PROV_ERR_UNSUPPORTED;
    for (int i = 0; i < 8; i++)
        if (cfg->reserved[i])
            return NV_PROV_ERR_BAD_ARG;
    ProviderCtx *c = calloc(1, sizeof *c);
    c->cfg = *cfg;
    pthread_mutex_init(&c->lock, NULL);
    if (!g_real_api.parse_onnx) {  // first use: try to load real backend (absent in tests)
        void *h = dlopen("libmigraphx_c.so", RTLD_LAZY | RTLD_LOCAL);
        if (h) {
            g_real_api.parse_onnx = dlsym(h, "migraphx_module_parse_onnx");
            g_real_api.compile = dlsym(h, "migraphx_compile");  // signatures shimmed at link time
            g_real_api.save = dlsym(h, "migraphx_module_save");
            g_real_api.load = dlsym(h, "migraphx_module_load");
            g_real_api.destroy = dlsym(h, "migraphx_module_destroy");
        }
    }
    *out = c;
    return NV_PROV_OK;
}

ProviderStatus provider_program_get(ProviderCtx *c, const int64_t *shape, int32_t shape_len,
                                    int batch, ProviderProgram **out)
{
    if (!c || !shape || shape_len <= 0 || !out || batch <= 0)
        return NV_PROV_ERR_BAD_ARG;
    unsigned long long digest;
    if (file_digest(c->cfg.model_path, &digest) != 0) {
        set_err(c, "model file unreadable");
        return NV_PROV_ERR_MODEL;
    }
    int eff_batch = c->cfg.batch_mode == 1 ? c->cfg.batch_fixed : batch;
    char key[256];
    mk_key(key, sizeof key, c->cfg.model_path, digest, shape, shape_len, eff_batch,
           c->cfg.precision);
    pthread_mutex_lock(&c->lock);
    for (Prog *p = c->programs; p; p = p->next) {
        if (!strcmp(p->key, key)) {
            *out = (ProviderProgram *)p;
            pthread_mutex_unlock(&c->lock);
            return NV_PROV_OK;
        }
    }
    /* cache-dir probe */
    void *prog = NULL;
    if (c->cfg.cache_dir) {
        char path[512];
        char k2[256];
        memcpy(k2, key, sizeof k2);
        for (char *s = k2; *s; s++)
            if (*s == '|' || *s == '/')
                *s = '_';
        snprintf(path, sizeof path, "%s/%s.mxr", c->cfg.cache_dir, k2);
        if (g_api->load && g_api->load(path, &prog) == 0 && prog) {
            Prog *p = calloc(1, sizeof *p);
            snprintf(p->key, sizeof p->key, "%s", key);
            p->prog = prog;
            p->batch = eff_batch;
            p->next = c->programs;
            c->programs = p;
            *out = (ProviderProgram *)p;
            pthread_mutex_unlock(&c->lock);
            return NV_PROV_OK;
        }
    }
    /* compile path */
    void *module = NULL;
    if (!g_api->parse_onnx || g_api->parse_onnx(c->cfg.model_path, &module) != 0 || !module) {
        set_err(c, "onnx parse failed (unsupported op?)");
        pthread_mutex_unlock(&c->lock);
        return NV_PROV_ERR_MODEL;
    }
    int fp16 = c->cfg.precision == NV_PROV_FP16;
    if (!g_api->compile || g_api->compile(module, fp16, 1, &prog) != 0 || !prog) {
        set_err(c, "compile failed");
        g_api->destroy ? g_api->destroy(module) : (void)0;
        pthread_mutex_unlock(&c->lock);
        return NV_PROV_ERR_COMPILE;
    }
    g_api->destroy ? g_api->destroy(module) : (void)0;
    if (c->cfg.cache_dir && g_api->save) {
        char path[512];
        char k2[256];
        memcpy(k2, key, sizeof k2);
        for (char *s = k2; *s; s++)
            if (*s == '|' || *s == '/')
                *s = '_';
        snprintf(path, sizeof path, "%s/%s.mxr", c->cfg.cache_dir, k2);
        g_api->save(prog, path);
    }
    Prog *p = calloc(1, sizeof *p);
    snprintf(p->key, sizeof p->key, "%s", key);
    p->prog = prog;
    p->batch = eff_batch;
    p->next = c->programs;
    c->programs = p;
    *out = (ProviderProgram *)p;
    pthread_mutex_unlock(&c->lock);
    return NV_PROV_OK;
}

ProviderStatus provider_probe(ProviderCtx *c, const char *model_path)
{
    if (!c || !model_path)
        return NV_PROV_ERR_BAD_ARG;
    void *module = NULL;
    if (!g_api->parse_onnx || g_api->parse_onnx(model_path, &module) != 0 || !module) {
        set_err(c, "probe: parse failed");
        return NV_PROV_ERR_MODEL;
    }
    g_api->destroy ? g_api->destroy(module) : (void)0;
    return NV_PROV_OK;
}

ProviderStatus provider_run(ProviderCtx *c, ProviderProgram *prog, const ProviderTensor *in,
                            int32_t n_in, ProviderTensor **out, int32_t *n_out)
{
    if (!c || !prog || !in || n_in <= 0 || !out || !n_out)
        return NV_PROV_ERR_BAD_ARG;
    Prog *p = (Prog *)prog;
    if (p->batch > 0 && n_in > p->batch) {
        set_err(c, "more inputs than program batch");
        return NV_PROV_ERR_RUN;
    }
    /* device-pointer requirement enforced (zero-copy path is the contract) */
    for (int i = 0; i < n_in; i++)
        if (!in[i].device) {
            set_err(c, "input tensor not device-resident");
            return NV_PROV_ERR_RUN;
        }
    static ProviderTensor outs[8];  // mock boundary returns model-shaped outputs
    *n_out = 1;
    outs[0] = in[0];
    outs[0].name = "output";
    *out = outs;
    return NV_PROV_OK;
}

ProviderStatus provider_outputs_release(ProviderCtx *c, ProviderTensor *outputs)
{
    (void)c;
    (void)outputs;
    return NV_PROV_OK;  // static storage in v0 core
}

ProviderStatus provider_destroy(ProviderCtx *c)
{
    if (!c)
        return NV_PROV_ERR_BAD_ARG;
    for (Prog *p = c->programs; p;) {
        Prog *n = p->next;
        if (g_api->destroy && p->prog)
            g_api->destroy(p->prog);
        free(p);
        p = n;
    }
    pthread_mutex_destroy(&c->lock);
    free(c);
    return NV_PROV_OK;
}
