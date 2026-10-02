/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * CPU contract for explicit ORT+MIGraphX selection. Calls the shipped
 * nvinferserver functions against a fake ORT C API. No GPU.
 */
#include "nvinferserver_engine.h"
#include "nvinferserver_ort.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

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
    CHECK(nvinferserver_provider_resolve(NVINFERSERVER_PROV_AUTO) == NVINFERSERVER_PROV_ORT_MIGRAPHX,
          "env ort-migraphx selects the EP");
    CHECK(nvinferserver_provider_resolve(NVINFERSERVER_PROV_NATIVE) == NVINFERSERVER_PROV_NATIVE,
          "explicit native ignores env");
    setenv("MAINSTREAM_INFER_PROVIDER", "ort_migraphx", 1);
    CHECK(nvinferserver_provider_resolve(NVINFERSERVER_PROV_AUTO) == NVINFERSERVER_PROV_ORT_MIGRAPHX,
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
    CHECK(nvinferserver_engine_native_attempts() == before + 1, "explicit fallback attempts native");
    CHECK(nvinferserver_ort_cpu_session_count() == 0, "cpu session count stays zero");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_resolve();
    test_native_does_not_dlopen();
    test_missing_symbol();
    test_device_and_fail();
    test_engine_paths();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinferserver_ort_ep ok\n");
    return 0;
}
