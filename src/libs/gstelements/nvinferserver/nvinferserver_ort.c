/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Optional ONNX Runtime + MIGraphX EP. dlopen/dlsym only — plugins do not
 * link libonnxruntime or libmigraphx_c. A CPU session is not success.
 */
#include "nvinferserver_ort.h"

#include "nvinferserver_ort_abi.h"

#include <dlfcn.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct OrtStatus OrtStatus;
typedef struct OrtEnv OrtEnv;
typedef struct OrtSession OrtSession;
typedef struct OrtSessionOptions OrtSessionOptions;
typedef struct OrtValue OrtValue;
typedef struct OrtMemoryInfo OrtMemoryInfo;
typedef struct OrtTensorTypeAndShapeInfo OrtTensorTypeAndShapeInfo;

typedef struct MsOrtApiBase {
    const void *(*GetApi)(uint32_t version);
    const char *(*GetVersionString)(void);
} MsOrtApiBase;

typedef void (*MsOrtLogFn)(void *param, int severity, const char *category, const char *logid,
                           const char *code_location, const char *message);

struct NvInferServerOrt {
    OrtEnv *env;
    OrtSessionOptions *opts;
    OrtSession *sess;
    MsOrtAllocator *alloc;
    int ep_selected;
    int device_id;
    uint64_t run_count;
    char providers[512];
    char ep_log[8192];
};

static void *g_lib;
static const void *g_api;
static const MsOrtApiBase *g_base;
static char g_loaded[512];
static char g_last_error[768];
static char g_version[64];
static char g_ep_log[8192];
static size_t g_ep_log_len;
static GMutex g_log_mu;
static int g_dlopen_count;
static int g_cpu_sessions;
static int g_live;

static void set_err(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_last_error, sizeof g_last_error, fmt, ap);
    va_end(ap);
}

static int load_fn(int idx, void *dst)
{
    void *fn = NULL;
    /* Every caller runs after ensure_ort bound g_api and passes an MS_ORT_* slot. */
    memcpy(&fn, (const char *)g_api + (size_t)idx * sizeof fn, sizeof fn);
    if (!fn)
        return -1;
    memcpy(dst, &fn, sizeof fn);
    return 0;
}

static void release_status(OrtStatus *st)
{
    void (*rel)(OrtStatus *) = NULL;
    if (!st)
        return;
    if (load_fn(MS_ORT_ReleaseStatus, &rel) == 0 && rel)
        rel(st);
}

static const char *status_msg(OrtStatus *st)
{
    const char *(*gm)(const OrtStatus *) = NULL;
    const char *m = "unknown";
    if (st && load_fn(MS_ORT_GetErrorMessage, &gm) == 0 && gm && gm(st))
        m = gm(st);
    return m;
}

static void init_log_mu(void)
{
    static gsize once;
    if (g_once_init_enter(&once)) {
        g_mutex_init(&g_log_mu);
        g_once_init_leave(&once, 1);
    }
}

static void clear_ep_log(void)
{
    init_log_mu();
    g_mutex_lock(&g_log_mu);
    g_ep_log_len = 0;
    g_ep_log[0] = 0;
    g_mutex_unlock(&g_log_mu);
}

static void note_log(const char *msg)
{
    size_t n;
    size_t room;
    if (!msg)
        return;
    if (!strstr(msg, "MIGraphX") && !strstr(msg, "migraphx") &&
        !strstr(msg, "disable_cpu_ep_fallback"))
        return;
    init_log_mu();
    g_mutex_lock(&g_log_mu);
    n = strlen(msg);
    room = sizeof g_ep_log - 1 - g_ep_log_len;
    if (room > 1) {
        if (n > room - 1)
            n = room - 1;
        memcpy(g_ep_log + g_ep_log_len, msg, n);
        g_ep_log_len += n;
        g_ep_log[g_ep_log_len++] = '\n';
        g_ep_log[g_ep_log_len] = 0;
    }
    g_mutex_unlock(&g_log_mu);
}

static void ort_log_cb(void *param, int severity, const char *category, const char *logid,
                       const char *code_location, const char *message)
{
    (void)param;
    (void)severity;
    (void)category;
    (void)logid;
    (void)code_location;
    note_log(message);
}

static void copy_ep_log(char *dst, size_t dstn)
{
    init_log_mu();
    g_mutex_lock(&g_log_mu);
    g_strlcpy(dst, g_ep_log, dstn);
    g_mutex_unlock(&g_log_mu);
}

static void ensure_mxr_cache(void)
{
    const char *cur = getenv("ORT_MIGRAPHX_MODEL_CACHE_PATH");
    const char *mx;
    const char *dir;
    if (cur && cur[0])
        return;
    mx = getenv("MAINSTREAM_MXR_CACHE");
    dir = (mx && mx[0]) ? mx : "/tmp/mainstream-ort-mxr";
    if (g_mkdir_with_parents(dir, 0755) != 0) {
        set_err("MIGraphX EP cache directory is not writable: %s", dir);
        return;
    }
    setenv("ORT_MIGRAPHX_MODEL_CACHE_PATH", dir, 0);
    if (!getenv("ORT_MIGRAPHX_CACHE_PATH") || !getenv("ORT_MIGRAPHX_CACHE_PATH")[0])
        setenv("ORT_MIGRAPHX_CACHE_PATH", dir, 0);
}

static int bind_api(void)
{
    void *sym;
    MsOrtApiBase *(*getbase)(void) = NULL;
    const void *api;
    sym = dlsym(g_lib, "OrtGetApiBase");
    if (!sym) {
        set_err("OrtGetApiBase missing in ONNX Runtime");
        return -1;
    }
    memcpy(&getbase, &sym, sizeof getbase);
    g_base = getbase();
    if (!g_base || !g_base->GetApi) {
        set_err("OrtGetApiBase returned no API");
        return -1;
    }
    if (g_base->GetVersionString && g_base->GetVersionString())
        g_strlcpy(g_version, g_base->GetVersionString(), sizeof g_version);
    else
        g_strlcpy(g_version, "unknown", sizeof g_version);
    api = g_base->GetApi(MS_ORT_API_VERSION);
    if (!api) {
        set_err("ONNX Runtime %s does not serve C API version %d", g_version, MS_ORT_API_VERSION);
        return -1;
    }
    g_api = api;
    return 0;
}

static int ensure_ort(const char *lib_path)
{
    const char *path = (lib_path && lib_path[0]) ? lib_path : getenv("MAINSTREAM_ORT_LIB");
    const char *cands[] = {"libonnxruntime.so.1", "libonnxruntime.so", NULL};
    if (g_lib) {
        if (path && path[0] && strcmp(path, g_loaded) != 0) {
            set_err("ONNX Runtime already loaded from %s", g_loaded[0] ? g_loaded : "soname");
            return -1;
        }
        return bind_api();
    }
    if (path && path[0]) {
        g_lib = dlopen(path, RTLD_NOW | RTLD_GLOBAL);
        if (!g_lib) {
            set_err("dlopen %s failed: %s", path, dlerror());
            return -1;
        }
        g_strlcpy(g_loaded, path, sizeof g_loaded);
    }
    else {
        int i;
        for (i = 0; cands[i]; i++) {
            g_lib = dlopen(cands[i], RTLD_NOW | RTLD_GLOBAL);
            if (g_lib) {
                g_strlcpy(g_loaded, cands[i], sizeof g_loaded);
                break;
            }
        }
        if (!g_lib) {
            const char *why = dlerror(); /* dlerror() clears what it returns */
            set_err("dlopen libonnxruntime failed: %s", why ? why : "not found");
            return -1;
        }
    }
    g_dlopen_count++;
    if (bind_api() != 0) {
        dlclose(g_lib);
        g_lib = NULL;
        g_api = NULL;
        g_loaded[0] = 0;
        return -1;
    }
    return 0;
}

static NvInferServerOrtEpResult fail_ep(NvInferServerOrt *s, NvInferServerOrt **out, int fallback,
                                        NvInferServerOrtEpResult hard)
{
    if (s)
        nvinferserver_ort_close(s);
    if (out)
        *out = NULL;
    if (fallback)
        return NVINFERSERVER_ORT_EP_FALLBACK_NATIVE;
    return hard;
}

static void fill_providers(NvInferServerOrt *s)
{
    OrtStatus *(*gap)(char ***, int *) = NULL;
    void (*rel)(char **, int) = NULL;
    OrtStatus *st;
    char **provs = NULL;
    int n = 0;
    int i;
    size_t used = 0;
    if (load_fn(MS_ORT_GetAvailableProviders, &gap) != 0)
        return;
    st = gap(&provs, &n);
    if (st) {
        release_status(st);
        return;
    }
    s->providers[0] = 0;
    for (i = 0; i < n && provs && provs[i]; i++) {
        size_t len = strlen(provs[i]);
        size_t sep = used ? 1 : 0;
        if (used + sep + len >= sizeof s->providers)
            break;
        if (sep)
            s->providers[used++] = ' ';
        memcpy(s->providers + used, provs[i], len);
        used += len;
        s->providers[used] = 0;
    }
    if (load_fn(MS_ORT_ReleaseAvailableProviders, &rel) == 0 && rel)
        rel(provs, n);
}

static void note_input_memory(NvInferServerOrt *s)
{
    OrtStatus *(*count_fn)(const OrtSession *, size_t *) = NULL;
    OrtStatus *(*mem_fn)(const OrtSession *, const OrtMemoryInfo **, size_t) = NULL;
    OrtStatus *(*name_fn)(const OrtMemoryInfo *, const char **) = NULL;
    void (*type_fn)(const OrtMemoryInfo *, int *) = NULL;
    const OrtMemoryInfo *infos[4];
    size_t n = 0;
    OrtStatus *st;
    const char *name = NULL;
    int dtype = -1;
    char line[256];
    if (load_fn(MS_ORT_SessionGetInputCount, &count_fn) != 0)
        return;
    st = count_fn(s->sess, &n);
    if (st || n == 0) {
        release_status(st);
        return;
    }
    if (n > 4)
        n = 4;
    if (load_fn(MS_ORT_SessionGetMemoryInfoForInputs, &mem_fn) != 0)
        return;
    memset(infos, 0, sizeof infos);
    st = mem_fn(s->sess, infos, n);
    if (st || !infos[0]) {
        release_status(st);
        return;
    }
    if (load_fn(MS_ORT_MemoryInfoGetName, &name_fn) == 0 && name_fn)
        name_fn(infos[0], &name);
    if (load_fn(MS_ORT_MemoryInfoGetDeviceType, &type_fn) == 0 && type_fn)
        type_fn(infos[0], &dtype);
    snprintf(line, sizeof line, "input_mem name=%s device_type=%d", name ? name : "?", dtype);
    note_log(line);
}

int nvinferserver_provider_resolve(int infer_provider)
{
    const char *env;
    if (infer_provider == NVINFERSERVER_PROV_ORT_MIGRAPHX)
        return NVINFERSERVER_PROV_ORT_MIGRAPHX;
    if (infer_provider == NVINFERSERVER_PROV_NATIVE)
        return NVINFERSERVER_PROV_NATIVE;
    env = getenv("MAINSTREAM_INFER_PROVIDER");
    if (env && (strcmp(env, "ort-migraphx") == 0 || strcmp(env, "ort_migraphx") == 0))
        return NVINFERSERVER_PROV_ORT_MIGRAPHX;
    return NVINFERSERVER_PROV_NATIVE;
}

NvInferServerOrtEpResult nvinferserver_ort_open_ep(const NvInferServerOrtEpOpts *opts,
                                                   NvInferServerOrt **out)
{
    NvInferServerOrt *s;
    OrtStatus *st = NULL;
    OrtStatus *(*create_env_log)(MsOrtLogFn, void *, int, const char *, OrtEnv **) = NULL;
    OrtStatus *(*create_env)(int, const char *, OrtEnv **) = NULL;
    OrtStatus *(*create_opts)(OrtSessionOptions **) = NULL;
    OrtStatus *(*add_cfg)(OrtSessionOptions *, const char *, const char *) = NULL;
    OrtStatus *(*append_mx)(OrtSessionOptions *, const MsOrtMxOpts *) = NULL;
    OrtStatus *(*append_legacy)(OrtSessionOptions *, int) = NULL;
    OrtStatus *(*create_sess)(const OrtEnv *, const char *, const OrtSessionOptions *,
                              OrtSession **) = NULL;
    OrtStatus *(*get_alloc)(MsOrtAllocator **) = NULL;
    MsOrtMxOpts mx;
    int fallback;
    int disable_cpu;
    if (out)
        *out = NULL;
    if (!opts || !opts->onnx_path || !opts->onnx_path[0]) {
        set_err("ORT MIGraphX EP requires an ONNX path");
        return NVINFERSERVER_ORT_EP_FAILED;
    }
    fallback = opts->fallback_native ? 1 : 0;
    disable_cpu = opts->disable_cpu_fallback;
    clear_ep_log();
    ensure_mxr_cache();
    if (ensure_ort(opts->lib_path) != 0)
        return fallback ? NVINFERSERVER_ORT_EP_FALLBACK_NATIVE : NVINFERSERVER_ORT_EP_MISSING;
    s = g_new0(NvInferServerOrt, 1);
    s->device_id = opts->device_id;
    if (load_fn(MS_ORT_CreateEnvWithCustomLogger, &create_env_log) == 0)
        st = create_env_log(ort_log_cb, NULL, MS_ORT_LOG_VERBOSE, "nvinferserver", &s->env);
    else if (load_fn(MS_ORT_CreateEnv, &create_env) == 0)
        st = create_env(MS_ORT_LOG_VERBOSE, "nvinferserver", &s->env);
    else {
        set_err("ORT CreateEnv missing");
        return fail_ep(s, out, fallback, NVINFERSERVER_ORT_EP_FAILED);
    }
    if (st || !s->env) {
        set_err("ORT CreateEnv failed: %s", status_msg(st));
        release_status(st);
        return fail_ep(s, out, fallback, NVINFERSERVER_ORT_EP_FAILED);
    }
    if (load_fn(MS_ORT_CreateSessionOptions, &create_opts) != 0) {
        set_err("ORT CreateSessionOptions missing");
        return fail_ep(s, out, fallback, NVINFERSERVER_ORT_EP_FAILED);
    }
    st = create_opts(&s->opts);
    if (st || !s->opts) {
        set_err("ORT CreateSessionOptions failed: %s", status_msg(st));
        release_status(st);
        return fail_ep(s, out, fallback, NVINFERSERVER_ORT_EP_FAILED);
    }
    if (disable_cpu) {
        if (load_fn(MS_ORT_AddSessionConfigEntry, &add_cfg) != 0) {
            set_err("ORT AddSessionConfigEntry missing; refusing CPU EP fallback");
            return fail_ep(s, out, fallback, NVINFERSERVER_ORT_EP_FAILED);
        }
        st = add_cfg(s->opts, "session.disable_cpu_ep_fallback", "1");
        if (st) {
            set_err("failed to disable ORT CPU EP fallback: %s", status_msg(st));
            release_status(st);
            return fail_ep(s, out, fallback, NVINFERSERVER_ORT_EP_FAILED);
        }
    }
    memset(&mx, 0, sizeof mx);
    mx.device_id = opts->device_id;
    mx.migraphx_mem_limit = (size_t)-1;
    if (load_fn(MS_ORT_AppendMIGraphX, &append_mx) == 0) {
        st = append_mx(s->opts, &mx);
    }
    else {
        void *sym = dlsym(g_lib, "OrtSessionOptionsAppendExecutionProvider_MIGraphX");
        if (!sym) {
            set_err(
                "ORT MIGraphX EP symbol missing (SessionOptionsAppendExecutionProvider_MIGraphX)");
            g_cpu_sessions += 0;
            return fail_ep(s, out, fallback, NVINFERSERVER_ORT_EP_MISSING);
        }
        memcpy(&append_legacy, &sym, sizeof append_legacy);
        st = append_legacy(s->opts, opts->device_id);
    }
    if (st) {
        set_err("ORT MIGraphX EP failed to initialize: %s", status_msg(st));
        release_status(st);
        return fail_ep(s, out, fallback, NVINFERSERVER_ORT_EP_FAILED);
    }
    /* EP append succeeded. Creating a session without that append would be a CPU session. */
    if (load_fn(MS_ORT_CreateSession, &create_sess) != 0) {
        set_err("ORT CreateSession missing");
        return fail_ep(s, out, fallback, NVINFERSERVER_ORT_EP_FAILED);
    }
    st = create_sess(s->env, opts->onnx_path, s->opts, &s->sess);
    if (st || !s->sess) {
        set_err("ORT session creation failed after MIGraphX EP append: %s", status_msg(st));
        release_status(st);
        return fail_ep(s, out, fallback, NVINFERSERVER_ORT_EP_FAILED);
    }
    if (load_fn(MS_ORT_GetAllocatorWithDefaultOptions, &get_alloc) == 0) {
        st = get_alloc(&s->alloc);
        if (st) {
            release_status(st);
            s->alloc = NULL;
        }
    }
    s->ep_selected = 1;
    fill_providers(s);
    note_input_memory(s);
    copy_ep_log(s->ep_log, sizeof s->ep_log);
    g_live++;
    if (out)
        *out = s;
    else
        nvinferserver_ort_close(s);
    g_last_error[0] = 0;
    return NVINFERSERVER_ORT_EP_OK;
}

gboolean nvinferserver_ort_available(void)
{
    if (g_lib)
        return TRUE;
    if (ensure_ort(NULL) != 0)
        return FALSE;
    return TRUE;
}

NvInferServerOrt *nvinferserver_ort_open(const char *onnx)
{
    NvInferServerOrtEpOpts o;
    NvInferServerOrt *s = NULL;
    const char *dev;
    if (nvinferserver_provider_resolve(NVINFERSERVER_PROV_AUTO) != NVINFERSERVER_PROV_ORT_MIGRAPHX)
        return NULL;
    memset(&o, 0, sizeof o);
    o.onnx_path = onnx;
    o.disable_cpu_fallback = 1;
    o.fallback_native = 0;
    dev = getenv("MAINSTREAM_ORT_DEVICE");
    if (dev && dev[0])
        o.device_id = atoi(dev);
    if (nvinferserver_ort_open_ep(&o, &s) != NVINFERSERVER_ORT_EP_OK)
        return NULL;
    return s;
}

void nvinferserver_ort_close(NvInferServerOrt *s)
{
    void (*rel_sess)(OrtSession *) = NULL;
    void (*rel_opts)(OrtSessionOptions *) = NULL;
    if (!s)
        return;
    if (g_api) {
        if (s->sess && load_fn(MS_ORT_ReleaseSession, &rel_sess) == 0 && rel_sess)
            rel_sess(s->sess);
        if (s->opts && load_fn(MS_ORT_ReleaseSessionOptions, &rel_opts) == 0 && rel_opts)
            rel_opts(s->opts);
    }
    /* OrtEnv is process-lifetime after the first CreateEnv. Do not ReleaseEnv.
     * A failed open never became a live EP session. */
    if (s->ep_selected && g_live > 0)
        g_live--;
    g_free(s);
}

static gboolean run_named(NvInferServerOrt *s, const char *const *names, const float *const *inputs,
                          const int64_t *const *shapes, const int32_t *shape_lens, int32_t n_in,
                          float **out, int64_t *oshape, int32_t *oshape_len, size_t *nelem)
{
    OrtStatus *(*cpu_mi)(int, int, OrtMemoryInfo **) = NULL;
    OrtStatus *(*mk_tensor)(OrtMemoryInfo *, void *, size_t, const int64_t *, size_t, int,
                            OrtValue **) = NULL;
    void (*rel_mi)(OrtMemoryInfo *) = NULL;
    void (*rel_val)(OrtValue *) = NULL;
    OrtStatus *(*run)(OrtSession *, void *, const char *const *, const OrtValue *const *, size_t,
                      const char *const *, size_t, OrtValue **) = NULL;
    OrtStatus *(*get_data)(OrtValue *, void **) = NULL;
    OrtStatus *(*out_name)(const OrtSession *, size_t, MsOrtAllocator *, char **) = NULL;
    OrtStatus *(*shape_info)(const OrtValue *, OrtTensorTypeAndShapeInfo **) = NULL;
    OrtStatus *(*dim_count)(const OrtTensorTypeAndShapeInfo *, size_t *) = NULL;
    OrtStatus *(*dims_fn)(const OrtTensorTypeAndShapeInfo *, int64_t *, size_t) = NULL;
    void (*rel_info)(OrtTensorTypeAndShapeInfo *) = NULL;
    OrtMemoryInfo *mi = NULL;
    OrtValue *vals[8];
    OrtValue *output = NULL;
    OrtStatus *st;
    const char *out_names[1];
    char *oname = NULL;
    const float *src = NULL;
    float *dst;
    size_t n = 1;
    int i;
    if (out)
        *out = NULL;
    if (nelem)
        *nelem = 0;
    if (oshape_len)
        *oshape_len = 0;
    if (!s || !s->ep_selected || !s->sess || !names || !inputs || !shapes || !shape_lens || !out ||
        !nelem || n_in < 1 || n_in > 8)
        return FALSE;
    memset(vals, 0, sizeof vals);
    if (load_fn(MS_ORT_CreateCpuMemoryInfo, &cpu_mi) != 0 ||
        load_fn(MS_ORT_CreateTensorWithDataAsOrtValue, &mk_tensor) != 0 ||
        load_fn(MS_ORT_Run, &run) != 0 || load_fn(MS_ORT_GetTensorMutableData, &get_data) != 0)
        return FALSE;
    st = cpu_mi(MS_ORT_ARENA_ALLOCATOR, MS_ORT_MEM_DEFAULT, &mi);
    if (st || !mi) {
        release_status(st);
        return FALSE;
    }
    for (i = 0; i < n_in; i++) {
        size_t count = 1;
        int d;
        if (!names[i] || !inputs[i] || !shapes[i] || shape_lens[i] <= 0) {
            if (load_fn(MS_ORT_ReleaseMemoryInfo, &rel_mi) == 0 && rel_mi)
                rel_mi(mi);
            return FALSE;
        }
        for (d = 0; d < shape_lens[i]; d++)
            count *= shapes[i][d] > 0 ? (size_t)shapes[i][d] : 1;
        st = mk_tensor(mi, (void *)inputs[i], count * sizeof(float), shapes[i],
                       (size_t)shape_lens[i], MS_ORT_FLOAT, &vals[i]);
        if (st || !vals[i]) {
            release_status(st);
            break;
        }
    }
    if (load_fn(MS_ORT_ReleaseMemoryInfo, &rel_mi) == 0 && rel_mi)
        rel_mi(mi);
    if (i != n_in) {
        if (load_fn(MS_ORT_ReleaseValue, &rel_val) == 0 && rel_val) {
            int j;
            for (j = 0; j < i; j++)
                if (vals[j])
                    rel_val(vals[j]);
        }
        return FALSE;
    }
    out_names[0] = "C";
    if (s->alloc && load_fn(MS_ORT_SessionGetOutputName, &out_name) == 0) {
        st = out_name(s->sess, 0, s->alloc, &oname);
        if (!st && oname)
            out_names[0] = oname;
        else
            release_status(st);
    }
    st = run(s->sess, NULL, names, (const OrtValue *const *)vals, (size_t)n_in, out_names, 1,
             &output);
    if (oname && s->alloc && s->alloc->Free)
        s->alloc->Free(s->alloc, oname);
    if (load_fn(MS_ORT_ReleaseValue, &rel_val) == 0 && rel_val) {
        for (i = 0; i < n_in; i++)
            if (vals[i])
                rel_val(vals[i]);
    }
    if (st || !output) {
        set_err("ORT Run failed: %s", status_msg(st));
        release_status(st);
        return FALSE;
    }
    st = get_data(output, (void **)&src);
    if (st || !src) {
        release_status(st);
        if (rel_val)
            rel_val(output);
        return FALSE;
    }
    if (load_fn(MS_ORT_GetTensorTypeAndShape, &shape_info) == 0 && shape_info) {
        OrtTensorTypeAndShapeInfo *info = NULL;
        st = shape_info(output, &info);
        if (!st && info) {
            size_t nd = 0;
            if (load_fn(MS_ORT_GetDimensionsCount, &dim_count) == 0 && dim_count)
                dim_count(info, &nd);
            if (oshape && oshape_len && nd > 0 && load_fn(MS_ORT_GetDimensions, &dims_fn) == 0 &&
                dims_fn) {
                int64_t dims[8];
                if (nd > 8)
                    nd = 8;
                dims_fn(info, dims, nd);
                *oshape_len = (int32_t)nd;
                n = 1;
                for (i = 0; i < (int)nd; i++) {
                    oshape[i] = dims[i];
                    n *= dims[i] > 0 ? (size_t)dims[i] : 1;
                }
            }
            if (load_fn(MS_ORT_ReleaseTensorTypeAndShapeInfo, &rel_info) == 0 && rel_info)
                rel_info(info);
        }
        else {
            release_status(st);
        }
    }
    dst = g_malloc(n * sizeof(float)); /* n >= 1: a product of factors >= 1 */
    memcpy(dst, src, n * sizeof(float));
    if (rel_val)
        rel_val(output);
    *out = dst;
    *nelem = n;
    s->run_count++;
    copy_ep_log(s->ep_log, sizeof s->ep_log);
    return TRUE;
}

gboolean nvinferserver_ort_run_named(NvInferServerOrt *s, const char *const *names,
                                     const float *const *inputs, const int64_t *const *shapes,
                                     const int32_t *shape_lens, int32_t n_in, float **out,
                                     int64_t *oshape, int32_t *oshape_len, size_t *nelem)
{
    return run_named(s, names, inputs, shapes, shape_lens, n_in, out, oshape, oshape_len, nelem);
}

gboolean nvinferserver_ort_run(NvInferServerOrt *s, const float *in, const int64_t *shape,
                               int32_t shape_len, const char *in_name, float **out, int64_t *oshape,
                               int32_t *oshape_len, size_t *nelem)
{
    const char *names[1];
    const float *inputs[1];
    const int64_t *shapes[1];
    int32_t lens[1];
    names[0] = in_name && in_name[0] ? in_name : "A";
    inputs[0] = in;
    shapes[0] = shape;
    lens[0] = shape_len;
    return run_named(s, names, inputs, shapes, lens, 1, out, oshape, oshape_len, nelem);
}

int nvinferserver_ort_ep_selected(const NvInferServerOrt *s)
{
    return s && s->ep_selected ? 1 : 0;
}

int nvinferserver_ort_ep_device_id(const NvInferServerOrt *s)
{
    return s ? s->device_id : -1;
}

uint64_t nvinferserver_ort_ep_run_count(const NvInferServerOrt *s)
{
    return s ? s->run_count : 0;
}

const char *nvinferserver_ort_ep_providers(const NvInferServerOrt *s)
{
    return s ? s->providers : "";
}

const char *nvinferserver_ort_ep_log(const NvInferServerOrt *s)
{
    return s ? s->ep_log : "";
}

const char *nvinferserver_ort_last_error(void)
{
    return g_last_error;
}

const char *nvinferserver_ort_runtime_version(void)
{
    return g_version[0] ? g_version : "unavailable";
}

int nvinferserver_ort_cpu_session_count(void)
{
    return g_cpu_sessions;
}

int nvinferserver_ort_dlopen_count(void)
{
    return g_dlopen_count;
}
