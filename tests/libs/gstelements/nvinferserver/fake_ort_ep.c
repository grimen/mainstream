/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Stand-in ONNX Runtime for the CPU contract. Exports only OrtGetApiBase.
 * MAINSTREAM_ORT_FAKE_EP=ok|fail|missing selects the EP append result.
 * MAINSTREAM_ORT_FAKE_DROP=<slot>[,<slot>...] leaves those C API slots NULL.
 * MAINSTREAM_ORT_FAKE_FAIL=<slot>[,<slot>...] makes those calls return a status.
 * MAINSTREAM_ORT_FAKE_API=none|nobase|noversion breaks GetApi / the base.
 * MAINSTREAM_ORT_FAKE_PROVIDERS=<a>,<b>,... replaces the provider list.
 * MAINSTREAM_ORT_FAKE_INPUTS=<n> is the session input count (default 2).
 * MAINSTREAM_ORT_FAKE_OUT_NDIM=<n> reports outputs with n dimensions (1-padded).
 * MAINSTREAM_ORT_FAKE_LOG=null|long adds a NULL or a 16 KiB MIGraphX log line.
 * Built with FAKE_ORT_LEGACY it also exports the pre-V2 MIGraphX append symbol.
 * The session "model" is Add: the output is the element-wise sum of the
 * inputs, shaped like the first input. Trace lines go to
 * MAINSTREAM_ORT_FAKE_TRACE.
 */
#include "nvinferserver_ort_abi.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void *g_slots[MS_ORT_API_SLOTS];
static int g_status_obj;
static int g_mi_obj;
typedef void (*FakeLogFn)(void *, int, const char *, const char *, const char *, const char *);
static FakeLogFn g_log_cb;

typedef struct FakeValue {
    float *data;
    int64_t shape[8];
    size_t nd;
    int owned;
} FakeValue;

typedef struct FakeInfo {
    int64_t shape[8];
    size_t nd;
} FakeInfo;

/* 1 when slot idx is listed in the comma-separated env var. */
static int slot_listed(const char *var, int idx)
{
    const char *v = getenv(var);
    char buf[256];
    char *tok, *save = NULL;
    if (!v || !v[0])
        return 0;
    snprintf(buf, sizeof buf, "%s", v);
    for (tok = strtok_r(buf, ",", &save); tok; tok = strtok_r(NULL, ",", &save)) {
        if (atoi(tok) == idx)
            return 1;
    }
    return 0;
}

static void *fail_status(int idx)
{
    return slot_listed("MAINSTREAM_ORT_FAKE_FAIL", idx) ? (void *)&g_status_obj : NULL;
}
static int g_env_obj;
static int g_opts_obj;
static int g_sess_obj;
static char g_prov_storage[] = "FakeEP";
static char *g_prov_list[8];

static const char *fake_mode(void)
{
    const char *m = getenv("MAINSTREAM_ORT_FAKE_EP");
    return (m && m[0]) ? m : "ok";
}

static void fake_trace(const char *line)
{
    const char *path = getenv("MAINSTREAM_ORT_FAKE_TRACE");
    FILE *f;
    if (!path || !path[0] || !line)
        return;
    f = fopen(path, "a");
    if (!f)
        return;
    fprintf(f, "%s\n", line);
    fclose(f);
}

static void slot_set(int idx, void *fn)
{
    if (idx >= 0 && idx < MS_ORT_API_SLOTS)
        g_slots[idx] = fn;
}

static const char *fake_version(void)
{
    return "fake-1.23.2";
}

static const char *fake_error_message(const void *st)
{
    (void)st;
    return "migraphx ep init failed";
}

static void *fake_create_env_log(void *cb, void *param, int severity, const char *logid, void **out)
{
    (void)param;
    (void)severity;
    (void)logid;
    if (fail_status(MS_ORT_CreateEnvWithCustomLogger))
        return fail_status(MS_ORT_CreateEnvWithCustomLogger);
    g_log_cb = (FakeLogFn)cb;
    if (out)
        *out = &g_env_obj;
    return NULL;
}

static void *fake_create_env(int severity, const char *logid, void **out)
{
    (void)severity;
    (void)logid;
    if (fail_status(MS_ORT_CreateEnv))
        return fail_status(MS_ORT_CreateEnv);
    g_log_cb = NULL;
    if (out)
        *out = &g_env_obj;
    return NULL;
}

static void fake_log(const char *msg)
{
    if (g_log_cb)
        g_log_cb(NULL, 1, "fake", "fake", "fake_ort_ep.c", msg);
}

static void *fake_create_opts(void **out)
{
    if (fail_status(MS_ORT_CreateSessionOptions))
        return fail_status(MS_ORT_CreateSessionOptions);
    if (out)
        *out = &g_opts_obj;
    return NULL;
}

static void *fake_add_cfg(void *opts, const char *key, const char *val)
{
    char line[192];
    (void)opts;
    snprintf(line, sizeof line, "config %s=%s", key ? key : "", val ? val : "");
    fake_trace(line);
    return fail_status(MS_ORT_AddSessionConfigEntry);
}

static void *fake_append_mx(void *opts, const MsOrtMxOpts *mx)
{
    char line[64];
    int id = mx ? mx->device_id : -1;
    const char *log = getenv("MAINSTREAM_ORT_FAKE_LOG");
    (void)opts;
    snprintf(line, sizeof line, "append device_id=%d", id);
    fake_trace(line);
    fake_log("[MIGraphX EP] appended");
    fake_log("graph optimizer: unrelated line");
    if (log && strcmp(log, "null") == 0)
        fake_log(NULL);
    if (log && strcmp(log, "long") == 0) {
        char *big = malloc(16384);
        memset(big, 'x', 16383);
        memcpy(big, "[MIGraphX EP] ", 14);
        big[16383] = 0;
        fake_log(big);
        fake_log("[MIGraphX EP] after the log is full");
        free(big);
    }
    if (strcmp(fake_mode(), "fail") == 0)
        return (void *)(intptr_t)1;
    return NULL;
}

static void *fake_create_session(const void *env, const char *path, const void *opts, void **out)
{
    (void)env;
    (void)path;
    (void)opts;
    fake_trace("create_session");
    if (fail_status(MS_ORT_CreateSession))
        return fail_status(MS_ORT_CreateSession);
    if (out)
        *out = &g_sess_obj;
    return NULL;
}

static void fake_alloc_free(MsOrtAllocator *a, void *p)
{
    (void)a;
    free(p);
}

static MsOrtAllocator g_alloc = {1, NULL, fake_alloc_free};

static void *fake_get_alloc(MsOrtAllocator **out)
{
    if (fail_status(MS_ORT_GetAllocatorWithDefaultOptions))
        return fail_status(MS_ORT_GetAllocatorWithDefaultOptions);
    *out = &g_alloc;
    return NULL;
}

static void *fake_input_count(const void *sess, size_t *n)
{
    (void)sess;
    if (fail_status(MS_ORT_SessionGetInputCount))
        return fail_status(MS_ORT_SessionGetInputCount);
    *n = getenv("MAINSTREAM_ORT_FAKE_INPUTS") ? (size_t)atoi(getenv("MAINSTREAM_ORT_FAKE_INPUTS"))
                                              : 2;
    return NULL;
}

static void *fake_input_mem(const void *sess, const void **infos, size_t n)
{
    (void)sess;
    if (fail_status(MS_ORT_SessionGetMemoryInfoForInputs))
        return fail_status(MS_ORT_SessionGetMemoryInfoForInputs);
    for (size_t i = 0; i < n; i++)
        infos[i] = &g_mi_obj;
    return NULL;
}

static void *fake_mem_name(const void *mi, const char **name)
{
    (void)mi;
    *name = "Cpu";
    return NULL;
}

static void fake_mem_type(const void *mi, int *type)
{
    (void)mi;
    *type = 0;
}

static void *fake_output_name(const void *sess, size_t idx, MsOrtAllocator *a, char **out)
{
    (void)sess;
    (void)a;
    if (fail_status(MS_ORT_SessionGetOutputName))
        return fail_status(MS_ORT_SessionGetOutputName);
    *out = strdup(idx == 0 ? "C" : "?");
    return NULL;
}

static void *fake_cpu_mi(int alloc, int mem, void **out)
{
    (void)alloc;
    (void)mem;
    if (fail_status(MS_ORT_CreateCpuMemoryInfo))
        return fail_status(MS_ORT_CreateCpuMemoryInfo);
    *out = &g_mi_obj;
    return NULL;
}

static int g_tensors_made;

static void *fake_make_tensor(void *mi, void *data, size_t bytes, const int64_t *shape, size_t nd,
                              int type, void **out)
{
    FakeValue *v;
    (void)mi;
    (void)bytes;
    (void)type;
    /* FAIL list on this slot fails the second tensor of a call. */
    if (fail_status(MS_ORT_CreateTensorWithDataAsOrtValue) && g_tensors_made++ == 1)
        return fail_status(MS_ORT_CreateTensorWithDataAsOrtValue);
    v = calloc(1, sizeof *v);
    v->data = data;
    v->nd = nd > 8 ? 8 : nd;
    memcpy(v->shape, shape, v->nd * sizeof shape[0]);
    *out = v;
    return NULL;
}

static void fake_release_value(void *p)
{
    FakeValue *v = p;
    if (!v)
        return;
    if (v->owned)
        free(v->data);
    free(v);
}

static void *fake_run(void *sess, void *ropts, const char *const *in_names, void *const *ins,
                      size_t n_in, const char *const *out_names, size_t n_out, void **outs)
{
    const FakeValue *a = ins[0];
    FakeValue *o;
    size_t n = 1;
    char line[160];
    (void)sess;
    (void)ropts;
    g_tensors_made = 0;
    snprintf(line, sizeof line, "run inputs=%zu first=%s output=%s", n_in, in_names[0],
             n_out ? out_names[0] : "");
    fake_trace(line);
    if (fail_status(MS_ORT_Run))
        return fail_status(MS_ORT_Run);
    for (size_t d = 0; d < a->nd; d++)
        n *= (size_t)a->shape[d];
    o = calloc(1, sizeof *o);
    o->data = calloc(n, sizeof(float));
    o->owned = 1;
    o->nd = a->nd;
    memcpy(o->shape, a->shape, sizeof o->shape);
    for (size_t i = 0; i < n_in; i++) {
        const FakeValue *v = ins[i];
        for (size_t k = 0; k < n; k++)
            o->data[k] += v->data[k];
    }
    outs[0] = o;
    return NULL;
}

static void *fake_get_data(void *v, void **out)
{
    if (fail_status(MS_ORT_GetTensorMutableData))
        return fail_status(MS_ORT_GetTensorMutableData);
    *out = ((FakeValue *)v)->data;
    return NULL;
}

static void *fake_shape_info(const void *v, void **out)
{
    FakeInfo *info;
    if (fail_status(MS_ORT_GetTensorTypeAndShape))
        return fail_status(MS_ORT_GetTensorTypeAndShape);
    info = calloc(1, sizeof *info);
    info->nd = ((const FakeValue *)v)->nd;
    memcpy(info->shape, ((const FakeValue *)v)->shape, sizeof info->shape);
    *out = info;
    return NULL;
}

static void *fake_dim_count(const void *info, size_t *n)
{
    const char *nd = getenv("MAINSTREAM_ORT_FAKE_OUT_NDIM");
    *n = nd ? (size_t)atoi(nd) : ((const FakeInfo *)info)->nd;
    return NULL;
}

static void *fake_dims(const void *info, int64_t *dims, size_t n)
{
    const FakeInfo *fi = info;
    for (size_t i = 0; i < n; i++)
        dims[i] = i < fi->nd && i < 8 ? fi->shape[i] : 1;
    return NULL;
}

static void fake_release(void *p)
{
    (void)p;
}

static void *fake_providers(char ***out, int *n)
{
    if (fail_status(MS_ORT_GetAvailableProviders))
        return fail_status(MS_ORT_GetAvailableProviders);
    const char *env = getenv("MAINSTREAM_ORT_FAKE_PROVIDERS");
    int count = 1;
    g_prov_list[0] = g_prov_storage;
    if (env) {
        static char buf[1024];
        char *save = NULL;
        snprintf(buf, sizeof buf, "%s", env);
        count = 0;
        for (char *t = strtok_r(buf, ",", &save); t && count < 8; t = strtok_r(NULL, ",", &save))
            g_prov_list[count++] = t;
    }
    if (out)
        *out = g_prov_list;
    if (n)
        *n = count;
    return NULL;
}

static void fake_release_providers(char **provs, int n)
{
    (void)provs;
    (void)n;
}

static const char *api_mode(void)
{
    const char *m = getenv("MAINSTREAM_ORT_FAKE_API");
    return m ? m : "";
}

static const void *fake_get_api(uint32_t version)
{
    if (version != MS_ORT_API_VERSION || strcmp(api_mode(), "none") == 0)
        return NULL;
    memset(g_slots, 0, sizeof g_slots);
    slot_set(MS_ORT_CreateEnv, (void *)fake_create_env);
    slot_set(MS_ORT_GetAllocatorWithDefaultOptions, (void *)fake_get_alloc);
    slot_set(MS_ORT_SessionGetInputCount, (void *)fake_input_count);
    slot_set(MS_ORT_SessionGetMemoryInfoForInputs, (void *)fake_input_mem);
    slot_set(MS_ORT_MemoryInfoGetName, (void *)fake_mem_name);
    slot_set(MS_ORT_MemoryInfoGetDeviceType, (void *)fake_mem_type);
    slot_set(MS_ORT_SessionGetOutputName, (void *)fake_output_name);
    slot_set(MS_ORT_CreateCpuMemoryInfo, (void *)fake_cpu_mi);
    slot_set(MS_ORT_ReleaseMemoryInfo, (void *)fake_release);
    slot_set(MS_ORT_CreateTensorWithDataAsOrtValue, (void *)fake_make_tensor);
    slot_set(MS_ORT_ReleaseValue, (void *)fake_release_value);
    slot_set(MS_ORT_Run, (void *)fake_run);
    slot_set(MS_ORT_GetTensorMutableData, (void *)fake_get_data);
    slot_set(MS_ORT_GetTensorTypeAndShape, (void *)fake_shape_info);
    slot_set(MS_ORT_GetDimensionsCount, (void *)fake_dim_count);
    slot_set(MS_ORT_GetDimensions, (void *)fake_dims);
    slot_set(MS_ORT_ReleaseTensorTypeAndShapeInfo, (void *)free);
    slot_set(MS_ORT_GetErrorMessage, (void *)fake_error_message);
    slot_set(MS_ORT_CreateEnvWithCustomLogger, (void *)fake_create_env_log);
    slot_set(MS_ORT_CreateSession, (void *)fake_create_session);
    slot_set(MS_ORT_CreateSessionOptions, (void *)fake_create_opts);
    slot_set(MS_ORT_ReleaseStatus, (void *)fake_release);
    slot_set(MS_ORT_ReleaseSession, (void *)fake_release);
    slot_set(MS_ORT_ReleaseSessionOptions, (void *)fake_release);
    slot_set(MS_ORT_GetAvailableProviders, (void *)fake_providers);
    slot_set(MS_ORT_ReleaseAvailableProviders, (void *)fake_release_providers);
    slot_set(MS_ORT_AddSessionConfigEntry, (void *)fake_add_cfg);
    if (strcmp(fake_mode(), "missing") != 0)
        slot_set(MS_ORT_AppendMIGraphX, (void *)fake_append_mx);
    for (int i = 0; i < MS_ORT_API_SLOTS; i++) {
        if (slot_listed("MAINSTREAM_ORT_FAKE_DROP", i))
            g_slots[i] = NULL;
    }
    return g_slots;
}

typedef struct FakeApiBase {
    const void *(*GetApi)(uint32_t version);
    const char *(*GetVersionString)(void);
} FakeApiBase;

static FakeApiBase g_base = {fake_get_api, fake_version};
static FakeApiBase g_no_version = {fake_get_api, NULL};
static FakeApiBase g_no_api = {NULL, NULL};

FakeApiBase *OrtGetApiBase(void)
{
    if (strcmp(api_mode(), "nobase") == 0)
        return &g_no_api;
    if (strcmp(api_mode(), "noversion") == 0)
        return &g_no_version;
    return &g_base;
}

#ifdef FAKE_ORT_LEGACY
/* The pre-V2 entry point some ONNX Runtime builds export instead of the API slot. */
void *OrtSessionOptionsAppendExecutionProvider_MIGraphX(void *opts, int device_id);
void *OrtSessionOptionsAppendExecutionProvider_MIGraphX(void *opts, int device_id)
{
    char line[64];
    (void)opts;
    snprintf(line, sizeof line, "legacy append device_id=%d", device_id);
    fake_trace(line);
    return strcmp(fake_mode(), "fail") == 0 ? (void *)&g_status_obj : NULL;
}
#endif
