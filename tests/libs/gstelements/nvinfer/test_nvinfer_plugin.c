/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * IPlugin / PluginFactory stand-in contract (issue #190).
 *
 * Frozen includes/nvdsinfer_custom_impl.h names NvDsInferPluginFactoryRuntimeGet
 * with nvinfer1::IPluginFactory — TensorRT types cannot exist here. Custom-lib
 * exports that Get symbol with a HIP vtable (or NvDsInferHipPluginEnqueue).
 * nvinfer must dlopen custom-lib-path, look up Get/InitializeInputLayers, and
 * invoke enqueue on the infer path (hit counter). Missing plugin symbols are
 * OK when not present. Without a plugin lib, dummy/YOLO is unchanged.
 *
 * Written from the frozen header + nvinfer-config-keys.txt before the loader.
 */
#include <dlfcn.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

#include "gstnvinfer.h"
#include "nvdsmeta.h"
#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvinfer_plugin.h"
#include "nvinfer_test_plugin_expect.h"

#ifndef NVINFER_TEST_PLUGIN_LIB
#define NVINFER_TEST_PLUGIN_LIB ""
#endif
#ifndef NVINFER_TEST_PARSE_LIB
#define NVINFER_TEST_PARSE_LIB ""
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef int (*hits_fn)(void);
typedef void (*reset_fn)(void);

static void *open_hits(hits_fn *enq, hits_fn *mgx, hits_fn *init, reset_fn *reset)
{
    void *h = dlopen(NVINFER_TEST_PLUGIN_LIB, RTLD_LAZY);
    if (enq)
        *enq = NULL;
    if (mgx)
        *mgx = NULL;
    if (init)
        *init = NULL;
    if (reset)
        *reset = NULL;
    if (!h)
        return NULL;
    if (enq)
        *enq = (hits_fn)dlsym(h, NVINFER_TEST_PLUGIN_ENQUEUE_HITS_NAME);
    if (mgx)
        *mgx = (hits_fn)dlsym(h, NVINFER_TEST_PLUGIN_MGX_HITS_NAME);
    if (init)
        *init = (hits_fn)dlsym(h, NVINFER_TEST_PLUGIN_INIT_HITS_NAME);
    if (reset)
        *reset = (reset_fn)dlsym(h, NVINFER_TEST_PLUGIN_RESET_NAME);
    return h;
}

static void test_missing_lib_no_crash(void)
{
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.custom_lib_path, "/no/such/libnvinfer_iplugin_missing.so",
              sizeof cfg.custom_lib_path);
    CHECK(nvinfer_engine_open(&cfg) == NULL, "missing plugin lib → no dummy engine");
}

static void test_parse_lib_without_get_is_not_plugin(void)
{
    NvInferCfg cfg;
    if (!NVINFER_TEST_PARSE_LIB[0])
        return;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PARSE_LIB, sizeof cfg.custom_lib_path);
    /* parse-bbox-func-name unset: parse-only .so has no Get/Enqueue. */
    CHECK(nvinfer_engine_open(&cfg) == NULL, "parse-only lib without Get is not a plugin dummy");
}

static void test_dummy_without_custom_lib_unchanged(void)
{
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_engine_open(&cfg) == NULL, "no onnx and no plugin → dummy NULL");
}

static void test_engine_dummy_invokes_enqueue(void)
{
    hits_fn enq = NULL, mgx = NULL, init = NULL;
    reset_fn reset = NULL;
    void *h;
    NvInferCfg cfg;
    NvInferEngine *eng;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    int hits0, init0;

    CHECK(NVINFER_TEST_PLUGIN_LIB[0] != 0, "fixture .so path");
    h = open_hits(&enq, &mgx, &init, &reset);
    CHECK(h && enq && init && reset, "fixture hit symbols");
    if (!h || !enq || !reset)
        return;
    reset();
    hits0 = enq();
    init0 = init();

    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PLUGIN_LIB, sizeof cfg.custom_lib_path);
    cfg.network_type = 100;
    cfg.unique_id = 1;
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng != NULL, "engine_open dummy + plugin (no onnx, no TensorRT)");
    if (!eng) {
        dlclose(h);
        return;
    }
    CHECK(nvinfer_engine_ready(eng), "plugin dummy is ready");
    CHECK(nvinfer_engine_backend(eng) && strcmp(nvinfer_engine_backend(eng), "dummy") == 0,
          "backend dummy");

    batch = nvds_create_batch_meta(1);
    fm = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, fm);
    CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch) == TRUE, "infer_frame dummy plugin");
    CHECK(enq() >= hits0 + 1, "plugin enqueue called >= 1");
    CHECK(init() >= init0 + 1, "NvDsInferInitializeInputLayers called");

    /* Second frame: enqueue again; init once. */
    CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch) == TRUE, "infer second");
    CHECK(enq() >= hits0 + 2, "enqueue second frame");
    CHECK(init() == init0 + 1, "InitializeInputLayers once");

    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
    dlclose(h);
}

static void test_plugin_open_missing_symbols_ok(void)
{
    NvInferPlugin *p = NULL;
    if (!NVINFER_TEST_PARSE_LIB[0])
        return;
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PARSE_LIB, &p), "dlopen parse lib for optional Get");
    CHECK(nvinfer_plugin_loaded(p) == 0, "missing Get/Enqueue is OK");
    nvinfer_plugin_close(p);
}

static void test_gst_dummy_plugin(void)
{
    hits_fn enq = NULL;
    reset_fn reset = NULL;
    void *h;
    char dir[] = "/tmp/nvinfer-iplugin-gst-XXXXXX";
    char path[256];
    char launch[1024];
    FILE *f;
    GError *err = NULL;
    GstElement *pipe;
    GstBus *bus;
    GstMessage *msg;
    int hits0;

    h = open_hits(&enq, NULL, NULL, &reset);
    CHECK(h && enq && reset, "gst fixture hits");
    if (!h || !enq || !reset)
        return;
    reset();
    hits0 = enq();

    CHECK(mkdtemp(dir) != NULL, "mkdtemp gst plugin");
    snprintf(path, sizeof path, "%s/pgie.txt", dir);
    f = fopen(path, "w");
    CHECK(f != NULL, "write gst ini");
    if (!f) {
        dlclose(h);
        return;
    }
    fprintf(f,
            "[property]\n"
            "gpu-id=0\n"
            "batch-size=1\n"
            "network-type=100\n"
            "gie-unique-id=1\n"
            "custom-lib-path=%s\n",
            NVINFER_TEST_PLUGIN_LIB);
    fclose(f);

    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=3 pattern=ball ! "
             "video/x-raw,format=NV12,width=64,height=48,framerate=30/1 ! "
             "nvinfer name=pgie config-file-path=%s ! fakesink sync=false",
             path);
    pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "parse dummy+plugin pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        dlclose(h);
        return;
    }
    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "play");
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    CHECK(msg != NULL, "gst plugin EOS/error");
    if (msg) {
        CHECK(GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "gst plugin EOS");
        gst_message_unref(msg);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    CHECK(enq() >= hits0 + 1, "gst infer invoked plugin enqueue");
    dlclose(h);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvinfer_register(NULL), "register");
    CHECK(NVINFER_TEST_PLUGIN_LIB[0] != 0, "NVINFER_TEST_PLUGIN_LIB");
    test_missing_lib_no_crash();
    test_dummy_without_custom_lib_unchanged();
    test_parse_lib_without_get_is_not_plugin();
    test_plugin_open_missing_symbols_ok();
    test_engine_dummy_invokes_enqueue();
    test_gst_dummy_plugin();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        fflush(stderr);
        return 1;
    }
    printf("nvinfer_plugin: all checks passed\n");
    fflush(stdout);
    return 0;
}
