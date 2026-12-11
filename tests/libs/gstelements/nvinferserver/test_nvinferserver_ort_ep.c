/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * CPU contract for explicit ORT+MIGraphX selection. Calls the shipped
 * nvinferserver functions against a fake ORT C API. No GPU.
 */
#include "nvinferserver_engine.h"
#include "nvinferserver_ort.h"
#include "nvinferserver_ort_abi.h"

#include <dlfcn.h>
#include <sys/stat.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvdsinfer.h"

static int g_fail;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s\n", msg);                                                     \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static const char *k_trace = "/tmp/nvinferserver-ort-ep-trace.txt";
static const char *k_missing = "/no/such-nvinferserver-332.onnx";

static void clear_trace(void)
{
    unlink(k_trace);
}

static char *read_trace(void)
{
    gchar *txt = NULL;
    if (!g_file_get_contents(k_trace, &txt, NULL, NULL))
        return g_strdup("");
    return txt;
}

static int find_at(const char *hay, const char *needle)
{
    const char *p;
    if (!hay || !needle)
        return -1;
    p = strstr(hay, needle);
    return p ? (int)(p - hay) : -1;
}

static void use_fake(const char *mode)
{
    unsetenv("MAINSTREAM_INFER_PROVIDER");
    unsetenv("MAINSTREAM_INFER_FALLBACK_NATIVE");
    setenv("MAINSTREAM_ORT_LIB", NVINFERSERVER_FAKE_ORT, 1);
    setenv("MAINSTREAM_ORT_FAKE_TRACE", k_trace, 1);
    if (mode)
        setenv("MAINSTREAM_ORT_FAKE_EP", mode, 1);
    else
        unsetenv("MAINSTREAM_ORT_FAKE_EP");
    clear_trace();
}

static void test_resolve(void)
{
    unsetenv("MAINSTREAM_INFER_PROVIDER");
    CHECK(nvinferserver_provider_resolve(NVINFERSERVER_PROV_AUTO) == NVINFERSERVER_PROV_NATIVE,
          "auto defaults to native");
    CHECK(nvinferserver_provider_resolve(NVINFERSERVER_PROV_NATIVE) == NVINFERSERVER_PROV_NATIVE,
          "explicit native");
    CHECK(nvinferserver_provider_resolve(NVINFERSERVER_PROV_ORT_MIGRAPHX) ==
              NVINFERSERVER_PROV_ORT_MIGRAPHX,
          "explicit ort-migraphx");
    setenv("MAINSTREAM_INFER_PROVIDER", "ort", 1);
    CHECK(nvinferserver_provider_resolve(NVINFERSERVER_PROV_AUTO) == NVINFERSERVER_PROV_NATIVE,
          "bare ort is not the EP choice");
    setenv("MAINSTREAM_INFER_PROVIDER", "ort-migraphx", 1);
    CHECK(nvinferserver_provider_resolve(NVINFERSERVER_PROV_AUTO) ==
              NVINFERSERVER_PROV_ORT_MIGRAPHX,
          "env ort-migraphx selects the EP");
    CHECK(nvinferserver_provider_resolve(NVINFERSERVER_PROV_NATIVE) == NVINFERSERVER_PROV_NATIVE,
          "explicit native ignores env");
    setenv("MAINSTREAM_INFER_PROVIDER", "ort_migraphx", 1);
    CHECK(nvinferserver_provider_resolve(NVINFERSERVER_PROV_AUTO) ==
              NVINFERSERVER_PROV_ORT_MIGRAPHX,
          "env ort_migraphx selects the EP");
    unsetenv("MAINSTREAM_INFER_PROVIDER");
}

static void test_native_does_not_dlopen(void)
{
    NvInferServerCfg cfg;
    int before;
    use_fake("ok");
    before = nvinferserver_ort_dlopen_count();
    nvinferserver_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, k_missing, sizeof cfg.onnx_file);
    cfg.infer_provider = NVINFERSERVER_PROV_AUTO;
    CHECK(nvinferserver_engine_open(&cfg) == NULL, "missing model does not open");
    CHECK(nvinferserver_ort_dlopen_count() == before, "auto/native does not dlopen ORT");

    setenv("MAINSTREAM_INFER_PROVIDER", "ort-migraphx", 1);
    cfg.infer_provider = NVINFERSERVER_PROV_NATIVE;
    CHECK(nvinferserver_engine_open(&cfg) == NULL, "explicit native still has no model");
    CHECK(nvinferserver_ort_dlopen_count() == before, "explicit native ignores ORT env");
    unsetenv("MAINSTREAM_INFER_PROVIDER");
}

static NvInferServerOrtEpOpts base_opts(int device, int fallback)
{
    NvInferServerOrtEpOpts o;
    memset(&o, 0, sizeof o);
    o.onnx_path = k_missing;
    o.device_id = device;
    o.fallback_native = fallback;
    o.lib_path = NVINFERSERVER_FAKE_ORT;
    o.disable_cpu_fallback = 1;
    return o;
}

static void test_missing_symbol(void)
{
    NvInferServerOrtEpOpts o = base_opts(9, 0);
    NvInferServerOrt *s = (NvInferServerOrt *)0x1;
    char *trace;
    NvInferServerOrtEpResult res;
    use_fake("missing");
    res = nvinferserver_ort_open_ep(&o, &s);
    trace = read_trace();
    CHECK(res == NVINFERSERVER_ORT_EP_MISSING, "missing EP symbol");
    CHECK(s == NULL, "missing EP does not return a session");
    CHECK(strstr(trace, "create_session") == NULL, "missing EP does not create a session");
    CHECK(strstr(trace, "append device_id=") == NULL, "missing EP does not append");
    CHECK(nvinferserver_ort_cpu_session_count() == 0, "missing EP is not a CPU session");
    g_free(trace);
}

static void test_device_and_fail(void)
{
    NvInferServerOrtEpOpts o = base_opts(7, 0);
    NvInferServerOrt *s = (NvInferServerOrt *)0x1;
    char *trace;
    int cfg_at, append_at, create_at;
    NvInferServerOrtEpResult res;
    use_fake("fail");
    res = nvinferserver_ort_open_ep(&o, &s);
    trace = read_trace();
    CHECK(res == NVINFERSERVER_ORT_EP_FAILED, "EP init failure");
    CHECK(s == NULL, "failed EP does not return a session");
    CHECK(strstr(trace, "append device_id=7") != NULL, "device id 7 reaches the EP struct");
    CHECK(strstr(trace, "create_session") == NULL, "failed append does not create a session");
    CHECK(nvinferserver_ort_cpu_session_count() == 0, "failed EP is not a CPU session");
    g_free(trace);

    o.fallback_native = 1;
    s = (NvInferServerOrt *)0x1;
    clear_trace();
    res = nvinferserver_ort_open_ep(&o, &s);
    CHECK(res == NVINFERSERVER_ORT_EP_FALLBACK_NATIVE, "explicit fallback flag");
    CHECK(s == NULL, "fallback does not keep an ORT session");

    use_fake("ok");
    o = base_opts(7, 0);
    s = NULL;
    res = nvinferserver_ort_open_ep(&o, &s);
    trace = read_trace();
    cfg_at = find_at(trace, "config session.disable_cpu_ep_fallback=1");
    append_at = find_at(trace, "append device_id=7");
    create_at = find_at(trace, "create_session");
    CHECK(res == NVINFERSERVER_ORT_EP_OK, "fake EP session");
    CHECK(s != NULL, "session pointer");
    CHECK(nvinferserver_ort_ep_selected(s) == 1, "ep selected after append");
    CHECK(nvinferserver_ort_ep_device_id(s) == 7, "stored device id");
    CHECK(cfg_at >= 0 && append_at > cfg_at && create_at > append_at,
          "config, then EP append, then session");
    CHECK(strstr(nvinferserver_ort_ep_providers(s), "MIGraphXExecutionProvider") == NULL,
          "fake providers are not treated as the real EP name");
    nvinferserver_ort_close(s);
    g_free(trace);
}

static void test_engine_paths(void)
{
    NvInferServerCfg cfg;
    NvInferServerEngine *eng;
    guint64 before;
    char *trace;
    use_fake("ok");
    nvinferserver_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, k_missing, sizeof cfg.onnx_file);
    cfg.infer_provider = NVINFERSERVER_PROV_ORT_MIGRAPHX;
    cfg.gpu_id = 4;
    eng = nvinferserver_engine_open(&cfg);
    trace = read_trace();
    CHECK(eng != NULL, "engine opens on explicit ORT choice");
    CHECK(strcmp(nvinferserver_engine_backend(eng), "ort-migraphx") == 0, "backend ort-migraphx");
    CHECK(nvinferserver_engine_ort_ep_selected(eng) == 1, "engine session selected the EP");
    CHECK(strstr(trace, "append device_id=4") != NULL, "engine passes gpu_id to the EP");
    CHECK(strstr(trace, "create_session") != NULL, "engine creates the session after append");
    nvinferserver_engine_close(eng);
    g_free(trace);

    use_fake("fail");
    cfg.ort_fallback_native = 0;
    before = nvinferserver_engine_native_attempts();
    eng = nvinferserver_engine_open(&cfg);
    trace = read_trace();
    CHECK(eng == NULL, "EP failure without fallback does not open");
    CHECK(nvinferserver_engine_native_attempts() == before, "no silent native fallback");
    CHECK(strstr(trace, "create_session") == NULL, "failed engine does not create an ORT session");
    g_free(trace);

    cfg.ort_fallback_native = 1;
    before = nvinferserver_engine_native_attempts();
    eng = nvinferserver_engine_open(&cfg);
    CHECK(eng == NULL, "fallback cannot compile a missing model");
    CHECK(nvinferserver_engine_native_attempts() == before + 1,
          "explicit fallback attempts native");
    CHECK(nvinferserver_ort_cpu_session_count() == 0, "cpu session count stays zero");
}

/* ---- Loading, session setup and Run through the ORT C API ------------- */

static void fake_slots(const char *drop, const char *fail)
{
    if (drop)
        setenv("MAINSTREAM_ORT_FAKE_DROP", drop, 1);
    else
        unsetenv("MAINSTREAM_ORT_FAKE_DROP");
    if (fail)
        setenv("MAINSTREAM_ORT_FAKE_FAIL", fail, 1);
    else
        unsetenv("MAINSTREAM_ORT_FAKE_FAIL");
}

static char *slot_str(int a)
{
    return g_strdup_printf("%d", a);
}

static NvInferServerOrtEpResult open_with(const char *drop, const char *fail, int fallback,
                                          NvInferServerOrt **out)
{
    NvInferServerOrtEpOpts o = base_opts(0, fallback);
    NvInferServerOrtEpResult res;
    fake_slots(drop, fail);
    res = nvinferserver_ort_open_ep(&o, out);
    fake_slots(NULL, NULL);
    return res;
}

/* Must run before any other open: the cache directory is exported once. */
static void test_cache_dir_and_loading(void)
{
    char dir[] = "/tmp/nvinferserver-mxr-XXXXXX";
    char *cache;
    NvInferServerOrtEpOpts o = base_opts(0, 0);
    NvInferServerOrt *s = NULL;
    struct stat st;
    int before;
    use_fake("ok");
    unsetenv("ORT_MIGRAPHX_MODEL_CACHE_PATH");
    unsetenv("ORT_MIGRAPHX_CACHE_PATH");
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    cache = g_build_filename(dir, "mxr", NULL);

    /* An unloadable runtime: MISSING, or FALLBACK_NATIVE when allowed. */
    setenv("MAINSTREAM_MXR_CACHE", "/proc/nvinferserver-no-cache", 1);
    o.lib_path = "/no/such/libonnxruntime.so.1";
    CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_MISSING, "no runtime");
    CHECK(s == NULL, "no session without a runtime");
    CHECK(strstr(nvinferserver_ort_last_error(), "/no/such") != NULL, "error names the path");
    CHECK(getenv("ORT_MIGRAPHX_MODEL_CACHE_PATH") == NULL, "unwritable cache is not exported");
    o.fallback_native = 1;
    CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_FALLBACK_NATIVE,
          "no runtime with explicit fallback");
    o.fallback_native = 0;

    /* MAINSTREAM_MXR_CACHE becomes the MIGraphX EP model cache. */
    setenv("MAINSTREAM_MXR_CACHE", cache, 1);
    CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_MISSING, "still no runtime");
    CHECK(g_strcmp0(getenv("ORT_MIGRAPHX_MODEL_CACHE_PATH"), cache) == 0,
          "ORT_MIGRAPHX_MODEL_CACHE_PATH is MAINSTREAM_MXR_CACHE");
    CHECK(g_strcmp0(getenv("ORT_MIGRAPHX_CACHE_PATH"), cache) == 0, "ORT_MIGRAPHX_CACHE_PATH too");
    CHECK(stat(cache, &st) == 0 && S_ISDIR(st.st_mode), "cache directory created");
    unsetenv("MAINSTREAM_MXR_CACHE");

    /* Default sonames, when the host has no ONNX Runtime. */
    {
        void *h1 = dlopen("libonnxruntime.so.1", RTLD_LAZY | RTLD_LOCAL);
        void *h2 = h1 ? NULL : dlopen("libonnxruntime.so", RTLD_LAZY | RTLD_LOCAL);
        if (!h1 && !h2) {
            unsetenv("MAINSTREAM_ORT_LIB");
            o.lib_path = NULL;
            CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_MISSING,
                  "no system ONNX Runtime");
            CHECK(!nvinferserver_ort_available(), "ORT not available");
            CHECK(strcmp(nvinferserver_ort_runtime_version(), "unavailable") == 0,
                  "no runtime version before a load");
            setenv("MAINSTREAM_ORT_LIB", NVINFERSERVER_FAKE_ORT, 1);
        }
        else {
            dlclose(h1 ? h1 : h2);
        }
    }

    /* A library that does not serve the C API is not loaded. */
    o.lib_path = NVINFERSERVER_FAKE_ORT;
    before = nvinferserver_ort_dlopen_count();
    setenv("MAINSTREAM_ORT_FAKE_API", "none", 1);
    CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_MISSING, "no C API v23");
    CHECK(strstr(nvinferserver_ort_last_error(), "API") != NULL, "error names the C API");
    setenv("MAINSTREAM_ORT_FAKE_API", "nobase", 1);
    CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_MISSING, "empty API base");
    CHECK(nvinferserver_ort_dlopen_count() == before + 2, "each attempt dlopens again");
    setenv("MAINSTREAM_ORT_FAKE_API", "noversion", 1);
    CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_OK, "no version string");
    CHECK(strcmp(nvinferserver_ort_runtime_version(), "unknown") == 0, "version unknown");
    nvinferserver_ort_close(s);
    unsetenv("MAINSTREAM_ORT_FAKE_API");
    CHECK(nvinferserver_ort_available(), "ORT available once loaded");
    s = NULL;
    CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_OK, "fake runtime");
    CHECK(strcmp(nvinferserver_ort_runtime_version(), "fake-1.23.2") == 0, "runtime version");
    nvinferserver_ort_close(s);
    CHECK(nvinferserver_ort_dlopen_count() == before + 3, "a loaded runtime is not reopened");

    /* A second, different runtime path is refused. */
    o.lib_path = "/opt/other/libonnxruntime.so.1";
    CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_MISSING, "second runtime");
    CHECK(strstr(nvinferserver_ort_last_error(), "already loaded") != NULL, "already loaded");
    g_free(cache);
}

static void test_session_setup_failures(void)
{
    static const struct {
        int drop;
        int fail;
        const char *what;
    } hard[] = {
        {MS_ORT_CreateEnvWithCustomLogger, -1, "CreateEnv fallback"},
        {-1, MS_ORT_CreateEnvWithCustomLogger, "CreateEnv status"},
        {MS_ORT_CreateSessionOptions, -1, "CreateSessionOptions missing"},
        {-1, MS_ORT_CreateSessionOptions, "CreateSessionOptions status"},
        {MS_ORT_AddSessionConfigEntry, -1, "AddSessionConfigEntry missing"},
        {-1, MS_ORT_AddSessionConfigEntry, "AddSessionConfigEntry status"},
        {MS_ORT_CreateSession, -1, "CreateSession missing"},
        {-1, MS_ORT_CreateSession, "CreateSession status"},
    };
    NvInferServerOrt *s = (NvInferServerOrt *)0x1;
    NvInferServerOrtEpOpts o = base_opts(0, 0);
    char both[64];
    use_fake("ok");
    for (size_t i = 0; i < G_N_ELEMENTS(hard); i++) {
        char *d = hard[i].drop >= 0 ? slot_str(hard[i].drop) : NULL;
        char *f = hard[i].fail >= 0 ? slot_str(hard[i].fail) : NULL;
        /* Dropping only the custom-logger slot leaves plain CreateEnv. */
        if (hard[i].drop == MS_ORT_CreateEnvWithCustomLogger) {
            snprintf(both, sizeof both, "%d", MS_ORT_CreateEnvWithCustomLogger);
            CHECK(open_with(both, NULL, 0, &s) == NVINFERSERVER_ORT_EP_OK,
                  "plain CreateEnv is enough");
            CHECK(strstr(nvinferserver_ort_ep_log(s), "MIGraphX") == NULL,
                  "no logger, no EP log lines");
            nvinferserver_ort_close(s);
            snprintf(both, sizeof both, "%d,%d", MS_ORT_CreateEnvWithCustomLogger,
                     MS_ORT_CreateEnv);
            CHECK(open_with(both, NULL, 0, &s) == NVINFERSERVER_ORT_EP_FAILED, "no CreateEnv");
            CHECK(s == NULL, "no session without CreateEnv");
            snprintf(both, sizeof both, "%d", MS_ORT_CreateEnvWithCustomLogger);
            g_free(d);
            d = NULL;
            f = g_strdup_printf("%d", MS_ORT_CreateEnv);
            CHECK(open_with(both, f, 0, &s) == NVINFERSERVER_ORT_EP_FAILED, "CreateEnv fails");
            g_free(f);
            continue;
        }
        s = (NvInferServerOrt *)0x1;
        CHECK(open_with(d, f, 0, &s) == NVINFERSERVER_ORT_EP_FAILED, hard[i].what);
        CHECK(s == NULL, hard[i].what);
        CHECK(nvinferserver_ort_last_error()[0] != 0, "failure leaves an error");
        CHECK(open_with(d, f, 1, &s) == NVINFERSERVER_ORT_EP_FALLBACK_NATIVE, hard[i].what);
        g_free(d);
        g_free(f);
    }
    CHECK(nvinferserver_ort_cpu_session_count() == 0, "no failure is a CPU session");

    /* Without disable_cpu_fallback the config entry is not required. */
    snprintf(both, sizeof both, "%d", MS_ORT_AddSessionConfigEntry);
    fake_slots(both, NULL);
    o.disable_cpu_fallback = 0;
    s = NULL;
    CHECK(nvinferserver_ort_open_ep(&o, &s) == NVINFERSERVER_ORT_EP_OK, "CPU fallback allowed");
    nvinferserver_ort_close(s);
    fake_slots(NULL, NULL);

    /* Optional introspection failing does not fail the EP session. */
    {
        static const int soft_fail[] = {
            MS_ORT_GetAllocatorWithDefaultOptions, MS_ORT_SessionGetInputCount,
            MS_ORT_SessionGetMemoryInfoForInputs, MS_ORT_GetAvailableProviders};
        static const int soft_drop[] = {MS_ORT_SessionGetInputCount,
                                        MS_ORT_SessionGetMemoryInfoForInputs,
                                        MS_ORT_GetAvailableProviders};
        for (size_t i = 0; i < G_N_ELEMENTS(soft_fail); i++) {
            char *f = slot_str(soft_fail[i]);
            s = NULL;
            CHECK(open_with(NULL, f, 0, &s) == NVINFERSERVER_ORT_EP_OK, "soft failure");
            CHECK(nvinferserver_ort_ep_selected(s), "soft failure keeps the EP");
            nvinferserver_ort_close(s);
            g_free(f);
        }
        for (size_t i = 0; i < G_N_ELEMENTS(soft_drop); i++) {
            char *d = slot_str(soft_drop[i]);
            s = NULL;
            CHECK(open_with(d, NULL, 0, &s) == NVINFERSERVER_ORT_EP_OK, "soft missing slot");
            nvinferserver_ort_close(s);
            g_free(d);
        }
    }

    /* Bad options. */
    s = (NvInferServerOrt *)0x1;
    CHECK(nvinferserver_ort_open_ep(NULL, &s) == NVINFERSERVER_ORT_EP_FAILED, "NULL options");
    CHECK(s == NULL, "NULL options clear the session");
    o = base_opts(0, 0);
    o.onnx_path = "";
    CHECK(nvinferserver_ort_open_ep(&o, NULL) == NVINFERSERVER_ORT_EP_FAILED, "empty ONNX path");
    o.onnx_path = k_missing;
    CHECK(nvinferserver_ort_open_ep(&o, NULL) == NVINFERSERVER_ORT_EP_OK,
          "a session nobody keeps is closed");
}

static void test_ep_log_and_providers(void)
{
    NvInferServerOrt *s = NULL;
    use_fake("ok");
    CHECK(open_with(NULL, NULL, 0, &s) == NVINFERSERVER_ORT_EP_OK, "EP session");
    CHECK(strstr(nvinferserver_ort_ep_log(s), "[MIGraphX EP] appended") != NULL,
          "EP log keeps MIGraphX runtime lines");
    CHECK(strstr(nvinferserver_ort_ep_log(s), "unrelated") == NULL,
          "EP log drops unrelated runtime lines");
    CHECK(strcmp(nvinferserver_ort_ep_providers(s), "FakeEP") == 0, "available providers");
    CHECK(nvinferserver_ort_ep_run_count(s) == 0, "no runs yet");
    nvinferserver_ort_close(s);
    CHECK(nvinferserver_ort_ep_selected(NULL) == 0 && nvinferserver_ort_ep_device_id(NULL) == -1 &&
              nvinferserver_ort_ep_run_count(NULL) == 0 &&
              strcmp(nvinferserver_ort_ep_providers(NULL), "") == 0 &&
              strcmp(nvinferserver_ort_ep_log(NULL), "") == 0,
          "NULL session accessors");
}

/* What the runtime reports is kept, bounded: every available provider in
 * order (cut at the 511-byte field), MIGraphX log lines up to the 8 KiB log,
 * a session with no or many inputs, and output ranks above the 8 dims the
 * caller's shape array holds. */
static void test_runtime_reports(void)
{
    static const float a[6] = {1, 2, 3, 4, 5, 6};
    static const int64_t shape[2] = {1, 6};
    NvInferServerOrt *s = NULL;
    float *out = NULL;
    int64_t oshape[8];
    int32_t olen = 0;
    size_t n = 0;
    char *many;

    use_fake("ok");
    setenv("MAINSTREAM_ORT_FAKE_PROVIDERS", "MIGraphXExecutionProvider,CPUExecutionProvider", 1);
    setenv("MAINSTREAM_ORT_FAKE_INPUTS", "0", 1);
    setenv("MAINSTREAM_ORT_FAKE_LOG", "null", 1);
    CHECK(open_with(NULL, NULL, 0, &s) == NVINFERSERVER_ORT_EP_OK, "session without inputs");
    CHECK(s && strcmp(nvinferserver_ort_ep_providers(s),
                      "MIGraphXExecutionProvider CPUExecutionProvider") == 0,
          "providers are space-separated in runtime order");
    CHECK(s && strstr(nvinferserver_ort_ep_log(s), "[MIGraphX EP] appended") != NULL,
          "a NULL runtime log message is ignored");
    nvinferserver_ort_close(s);
    s = NULL;

    many = g_strnfill(300, 'P');
    {
        gchar *list = g_strdup_printf("%s,%s,Tail", many, many);
        setenv("MAINSTREAM_ORT_FAKE_PROVIDERS", list, 1);
        g_free(list);
    }
    setenv("MAINSTREAM_ORT_FAKE_INPUTS", "6", 1);
    setenv("MAINSTREAM_ORT_FAKE_LOG", "long", 1);
    setenv("MAINSTREAM_ORT_FAKE_OUT_NDIM", "9", 1);
    CHECK(open_with(NULL, NULL, 0, &s) == NVINFERSERVER_ORT_EP_OK, "session with six inputs");
    CHECK(s && strcmp(nvinferserver_ort_ep_providers(s), many) == 0,
          "a provider that does not fit ends the list");
    CHECK(s && strlen(nvinferserver_ort_ep_log(s)) < 8192 &&
              strstr(nvinferserver_ort_ep_log(s), "after the log is full") == NULL,
          "the EP log stays bounded");
    if (s) {
        CHECK(nvinferserver_ort_run(s, a, shape, 2, "A", &out, oshape, &olen, &n) && out,
              "Run with a rank-9 output");
        CHECK(olen == 8, "output rank is cut to the 8 dims the caller holds");
        g_free(out);
    }
    nvinferserver_ort_close(s);
    g_free(many);
    unsetenv("MAINSTREAM_ORT_FAKE_PROVIDERS");
    unsetenv("MAINSTREAM_ORT_FAKE_INPUTS");
    unsetenv("MAINSTREAM_ORT_FAKE_LOG");
    unsetenv("MAINSTREAM_ORT_FAKE_OUT_NDIM");
}

static void test_run(void)
{
    static const float a[6] = {1, 2, 3, 4, 5, 6};
    static const float b[6] = {10, 20, 30, 40, 50, 60};
    static const int64_t shape[2] = {1, 6};
    const char *names[2] = {"A", "B"};
    const float *inputs[2] = {a, b};
    const int64_t *shapes[2] = {shape, shape};
    const int32_t lens[2] = {2, 2};
    NvInferServerOrt *s = NULL;
    float *out = NULL;
    int64_t oshape[8];
    int32_t olen = 0;
    size_t n = 0;
    char *trace;
    char *f;

    use_fake("ok");
    CHECK(open_with(NULL, NULL, 0, &s) == NVINFERSERVER_ORT_EP_OK, "EP session for Run");
    if (!s)
        return;
    clear_trace();
    CHECK(nvinferserver_ort_run(s, a, shape, 2, "A", &out, oshape, &olen, &n), "Run one input");
    CHECK(n == 6 && olen == 2 && oshape[0] == 1 && oshape[1] == 6, "output shape");
    CHECK(out && out[0] == 1.f && out[5] == 6.f, "output values");
    trace = read_trace();
    CHECK(strstr(trace, "run inputs=1 first=A output=C") != NULL, "Run names input and output");
    g_free(trace);
    g_free(out);
    CHECK(nvinferserver_ort_run(s, a, shape, 2, NULL, &out, oshape, &olen, &n) && out,
          "default input name");
    g_free(out);
    CHECK(nvinferserver_ort_run_named(s, names, inputs, shapes, lens, 2, &out, oshape, &olen, &n),
          "Run two inputs");
    CHECK(out && n == 6 && out[0] == 11.f && out[5] == 66.f, "two-input Add output");
    g_free(out);
    CHECK(nvinferserver_ort_ep_run_count(s) == 3, "run count");

    CHECK(!nvinferserver_ort_run(NULL, a, shape, 2, "A", &out, oshape, &olen, &n), "NULL session");
    CHECK(!nvinferserver_ort_run_named(s, names, inputs, shapes, lens, 0, &out, oshape, &olen, &n),
          "zero inputs");
    CHECK(!nvinferserver_ort_run_named(s, names, inputs, shapes, lens, 9, &out, oshape, &olen, &n),
          "too many inputs");
    CHECK(!nvinferserver_ort_run(s, NULL, shape, 2, "A", &out, oshape, &olen, &n), "NULL input");
    CHECK(!nvinferserver_ort_run(s, a, shape, 2, "A", NULL, oshape, &olen, &n), "NULL output");

    f = g_strdup_printf("%d", MS_ORT_Run);
    fake_slots(NULL, f);
    CHECK(!nvinferserver_ort_run(s, a, shape, 2, "A", &out, oshape, &olen, &n), "Run status");
    CHECK(strstr(nvinferserver_ort_last_error(), "Run") != NULL, "Run failure error");
    g_free(f);
    f = g_strdup_printf("%d", MS_ORT_CreateTensorWithDataAsOrtValue);
    fake_slots(NULL, f);
    CHECK(!nvinferserver_ort_run_named(s, names, inputs, shapes, lens, 2, &out, oshape, &olen, &n),
          "second input tensor fails");
    g_free(f);
    f = g_strdup_printf("%d", MS_ORT_CreateCpuMemoryInfo);
    fake_slots(NULL, f);
    CHECK(!nvinferserver_ort_run(s, a, shape, 2, "A", &out, oshape, &olen, &n), "memory info");
    g_free(f);
    f = g_strdup_printf("%d", MS_ORT_GetTensorMutableData);
    fake_slots(NULL, f);
    CHECK(!nvinferserver_ort_run(s, a, shape, 2, "A", &out, oshape, &olen, &n), "output data");
    g_free(f);
    f = g_strdup_printf("%d,%d", MS_ORT_GetTensorTypeAndShape, MS_ORT_SessionGetOutputName);
    fake_slots(NULL, f);
    CHECK(nvinferserver_ort_run(s, a, shape, 2, "A", &out, oshape, &olen, &n) && out,
          "Run without shape info or output name");
    CHECK(olen == 0, "no shape reported");
    g_free(out);
    g_free(f);
    fake_slots(NULL, NULL);
    {
        const char *bad_names[2] = {"A", NULL};
        CHECK(!nvinferserver_ort_run_named(s, bad_names, inputs, shapes, lens, 2, &out, oshape,
                                           &olen, &n),
              "unnamed second input");
    }
    nvinferserver_ort_close(s);

    /* A runtime without Run or shape slots. */
    f = g_strdup_printf("%d", MS_ORT_GetTensorTypeAndShape);
    s = NULL;
    fake_slots(f, NULL);
    CHECK(nvinferserver_ort_open_ep(
              &(NvInferServerOrtEpOpts){k_missing, 0, 0, NVINFERSERVER_FAKE_ORT, 1}, &s) ==
              NVINFERSERVER_ORT_EP_OK,
          "session without shape slot");
    CHECK(nvinferserver_ort_run(s, a, shape, 2, "A", &out, oshape, &olen, &n) && out,
          "Run without shape slot");
    g_free(out);
    nvinferserver_ort_close(s);
    g_free(f);
    f = g_strdup_printf("%d", MS_ORT_Run);
    s = NULL;
    fake_slots(f, NULL);
    CHECK(nvinferserver_ort_open_ep(
              &(NvInferServerOrtEpOpts){k_missing, 0, 0, NVINFERSERVER_FAKE_ORT, 1}, &s) ==
              NVINFERSERVER_ORT_EP_OK,
          "session without Run");
    CHECK(!nvinferserver_ort_run(s, a, shape, 2, "A", &out, oshape, &olen, &n), "no Run slot");
    nvinferserver_ort_close(s);
    g_free(f);
    fake_slots(NULL, NULL);
}

static void test_legacy_open(void)
{
    NvInferServerOrt *s;
    use_fake("ok");
    unsetenv("MAINSTREAM_INFER_PROVIDER");
    CHECK(nvinferserver_ort_open(k_missing) == NULL, "legacy open needs the ort-migraphx choice");
    setenv("MAINSTREAM_INFER_PROVIDER", "ort-migraphx", 1);
    setenv("MAINSTREAM_ORT_DEVICE", "3", 1);
    s = nvinferserver_ort_open(k_missing);
    CHECK(s != NULL && nvinferserver_ort_ep_device_id(s) == 3, "MAINSTREAM_ORT_DEVICE");
    nvinferserver_ort_close(s);
    use_fake("fail"); /* resets the provider choice */
    setenv("MAINSTREAM_INFER_PROVIDER", "ort-migraphx", 1);
    CHECK(nvinferserver_ort_open(k_missing) == NULL, "legacy open never returns a failed EP");
    unsetenv("MAINSTREAM_ORT_DEVICE");
    unsetenv("MAINSTREAM_INFER_PROVIDER");
}

/* The element engine on ORT: frame in, output tensor meta out. */
static void test_engine_ort_infer(void)
{
    NvInferServerCfg cfg;
    NvInferServerEngine *eng;
    GstVideoInfo info;
    GstBuffer *buf;
    GstVideoFrame vf;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    guint64 before;
    use_fake("ok");
    nvinferserver_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, k_missing, sizeof cfg.onnx_file);
    cfg.infer_provider = NVINFERSERVER_PROV_ORT_MIGRAPHX;
    cfg.output_tensor_meta = TRUE;
    cfg.unique_id = 5;
    eng = nvinferserver_engine_open(&cfg);
    CHECK(eng && nvinferserver_engine_ready(eng), "ORT engine ready");
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 8, 8);
    buf = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(&info), NULL);
    gst_buffer_memset(buf, 0, 40, GST_VIDEO_INFO_SIZE(&info));
    gst_video_frame_map(&vf, &info, buf, GST_MAP_READ);
    for (int pass = 0; pass < 2 && eng; pass++) {
        int tensors = 0;
        NvDsInferTensorMeta *tm = NULL;
        char *f = pass ? g_strdup_printf("%d", MS_ORT_Run) : NULL;
        fake_slots(NULL, f);
        batch = nvds_create_batch_meta(1);
        fm = nvds_acquire_frame_meta_from_pool(batch);
        nvds_add_frame_meta_to_batch(batch, fm);
        /* A failed run fails the frame (DeepStream: "inference failed"). */
        CHECK(nvinferserver_engine_infer_frame(eng, &vf, fm, batch) == !pass, "ORT infer_frame");
        if (pass)
            CHECK(nvinferserver_engine_error(eng)[0], "failed ORT run has an error");
        for (GList *u = fm->frame_user_meta_list; u; u = u->next) {
            NvDsUserMeta *um = u->data;
            if (um->base_meta.meta_type == NVDSINFER_TENSOR_OUTPUT_META) {
                tensors++;
                tm = um->user_meta_data;
            }
        }
        if (!pass) {
            CHECK(tensors == 1 && tm, "ORT output becomes tensor meta");
            CHECK(tm && tm->unique_id == 5 &&
                      tm->output_layers_info[0].inferDims.numElements == 192,
                  "ORT tensor meta shape");
            CHECK(tm && ((float *)tm->out_buf_ptrs_host[0])[0] == 40.f, "ORT tensor meta values");
        }
        else {
            CHECK(tensors == 0, "failed ORT run attaches nothing");
        }
        nvds_destroy_batch_meta(batch);
        fake_slots(NULL, NULL);
        g_free(f);
    }
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
    nvinferserver_engine_close(eng);

    /* MAINSTREAM_INFER_FALLBACK_NATIVE allows the native path after an EP failure. */
    use_fake("fail");
    cfg.ort_fallback_native = 0;
    setenv("MAINSTREAM_INFER_FALLBACK_NATIVE", "1", 1);
    before = nvinferserver_engine_native_attempts();
    CHECK(nvinferserver_engine_open(&cfg) == NULL, "fallback cannot compile a missing model");
    CHECK(nvinferserver_engine_native_attempts() == before + 1, "env fallback attempts native");
    setenv("MAINSTREAM_INFER_FALLBACK_NATIVE", "0", 1);
    before = nvinferserver_engine_native_attempts();
    CHECK(nvinferserver_engine_open(&cfg) == NULL, "fallback 0 is off");
    CHECK(nvinferserver_engine_native_attempts() == before, "env fallback 0 does not fall back");
    unsetenv("MAINSTREAM_INFER_FALLBACK_NATIVE");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_cache_dir_and_loading();
    test_resolve();
    test_native_does_not_dlopen();
    test_missing_symbol();
    test_device_and_fail();
    test_engine_paths();
    test_session_setup_failures();
    test_ep_log_and_providers();
    test_run();
    test_runtime_reports();
    test_legacy_open();
    test_engine_ort_infer();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinferserver_ort_ep ok\n");
    return 0;
}
