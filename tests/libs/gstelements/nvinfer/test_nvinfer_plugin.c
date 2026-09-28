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
#include <glob.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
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
#ifndef NVINFER_TEST_STANDALONE_LIB
#define NVINFER_TEST_STANDALONE_LIB ""
#endif
#ifndef NVINFER_REPO_ROOT
#define NVINFER_REPO_ROOT "."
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
typedef void (*mode_fn)(int);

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

/* A custom layer must receive the actual tensor shape and its result must be
 * available to inference; it may not mutate producer-owned input storage. */
static void test_tensor_callback_and_lifecycle(void)
{
    const int64_t shape[2] = {2, 2};
    const float input[4] = {1.f, 2.f, 3.f, 4.f};
    const float *output = NULL;
    NvInferPlugin *p = NULL;
    void *h = dlopen(NVINFER_TEST_PLUGIN_LIB, RTLD_LAZY);
    mode_fn set_mode = h ? (mode_fn)dlsym(h, "nvinfer_test_plugin_set_mode") : NULL;
    hits_fn last_elements = h ? (hits_fn)dlsym(h, "nvinfer_test_plugin_last_elements") : NULL;
    hits_fn last_device = h ? (hits_fn)dlsym(h, "nvinfer_test_plugin_last_device") : NULL;
    hits_fn destroy_hits = h ? (hits_fn)dlsym(h, "nvinfer_test_plugin_destroy_hits") : NULL;
    reset_fn reset = h ? (reset_fn)dlsym(h, NVINFER_TEST_PLUGIN_RESET_NAME) : NULL;
    CHECK(h && set_mode && last_elements && last_device && destroy_hits && reset,
          "tensor fixture controls");
    if (!h || !set_mode || !last_elements || !last_device || !destroy_hits || !reset)
        return;
    reset();
    set_mode(1); /* multiply each tensor element by two */
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p), "open tensor plugin");
    CHECK(p && nvinfer_plugin_loaded(p), "factory yields plugin");
    if (p) {
        CHECK(nvinfer_plugin_init_inputs(p, 2, 32, 24, 3), "initialize inputs");
        CHECK(nvinfer_plugin_process_tensor(p, input, 0, shape, 2, &output),
              "process four real input elements");
        CHECK(output && output[0] == 2.f && output[3] == 8.f,
              "custom layer result is available to inference");
        CHECK(input[0] == 1.f && input[3] == 4.f, "producer tensor remains owned by producer");
        CHECK(last_elements() == 4 && last_device() == 0, "shape and host residency passed");
        nvinfer_plugin_close(p);
    }
    CHECK(destroy_hits() == 1, "factory destroy called once");
    set_mode(0);
    dlclose(h);
}

static void test_callback_failures_stop_inference(void)
{
    NvInferCfg cfg;
    NvInferEngine *eng;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    void *h = dlopen(NVINFER_TEST_PLUGIN_LIB, RTLD_LAZY);
    mode_fn set_mode = h ? (mode_fn)dlsym(h, "nvinfer_test_plugin_set_mode") : NULL;
    reset_fn reset = h ? (reset_fn)dlsym(h, NVINFER_TEST_PLUGIN_RESET_NAME) : NULL;
    hits_fn enq = h ? (hits_fn)dlsym(h, NVINFER_TEST_PLUGIN_ENQUEUE_HITS_NAME) : NULL;
    CHECK(h && set_mode && reset && enq, "failure fixture controls");
    if (!h || !set_mode || !reset || !enq)
        return;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PLUGIN_LIB, sizeof cfg.custom_lib_path);
    cfg.network_type = 100;
    cfg.unique_id = 1;
    batch = nvds_create_batch_meta(1);
    fm = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, fm);

    reset();
    set_mode(3); /* NvDsInferInitializeInputLayers returns false */
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng != NULL, "engine with failing init fixture opens");
    if (eng) {
        CHECK(!nvinfer_engine_infer_frame(eng, NULL, fm, batch), "init failure stops frame");
        CHECK(enq() == 0, "no enqueue after failed init");
        nvinfer_engine_close(eng);
    }

    reset();
    set_mode(2); /* IPlugin::enqueue returns an error */
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng != NULL, "engine with failing enqueue fixture opens");
    if (eng) {
        CHECK(!nvinfer_engine_infer_frame(eng, NULL, fm, batch), "enqueue failure stops frame");
        nvinfer_engine_close(eng);
    }
    set_mode(0);
    nvds_destroy_batch_meta(batch);
    dlclose(h);
}

static void test_secondary_plugin_is_invoked(void)
{
    NvInferCfg cfg;
    NvInferEngine *eng;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    NvDsObjectMeta *obj;
    void *h = dlopen(NVINFER_TEST_PLUGIN_LIB, RTLD_LAZY);
    hits_fn enq = h ? (hits_fn)dlsym(h, NVINFER_TEST_PLUGIN_ENQUEUE_HITS_NAME) : NULL;
    reset_fn reset = h ? (reset_fn)dlsym(h, NVINFER_TEST_PLUGIN_RESET_NAME) : NULL;
    CHECK(h && enq && reset, "secondary fixture controls");
    if (!h || !enq || !reset)
        return;
    reset();
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PLUGIN_LIB, sizeof cfg.custom_lib_path);
    cfg.network_type = 100;
    cfg.unique_id = 2;
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng != NULL, "secondary plugin dummy opens");
    batch = nvds_create_batch_meta(1);
    fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 32;
    fm->source_frame_height = 32;
    nvds_add_frame_meta_to_batch(batch, fm);
    obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->rect_params.left = 2;
    obj->rect_params.top = 2;
    obj->rect_params.width = 16;
    obj->rect_params.height = 16;
    nvds_add_obj_meta_to_frame(fm, obj, NULL);
    if (eng) {
        CHECK(nvinfer_engine_infer_objects(eng, NULL, fm, batch),
              "secondary plugin processes object without video buffer");
        CHECK(enq() == 1, "one enqueue for one secondary object");
        nvinfer_engine_close(eng);
    }
    nvds_destroy_batch_meta(batch);
    dlclose(h);
}

static int mgx_lib_present(void)
{
    static const char *paths[] = {"libmigraphx_c.so", "/opt/rocm/lib/libmigraphx_c.so",
                                  "/opt/rocm/lib/libmigraphx_c.so.3", NULL};
    for (int i = 0; paths[i]; i++) {
        void *lib = dlopen(paths[i], RTLD_LAZY | RTLD_LOCAL);
        if (lib) {
            dlclose(lib);
            return 1;
        }
    }
    return 0;
}

/* The registered custom op's result must flow into the provider input. */
static void test_migraphx_custom_op_values(void)
{
    if (!mgx_lib_present())
        return;
    float input[3 * 8 * 8];
    const float *output = NULL;
    const int64_t shape[4] = {1, 3, 8, 8};
    void *h = dlopen(NVINFER_TEST_PLUGIN_LIB, RTLD_LAZY);
    mode_fn set_mode = h ? (mode_fn)dlsym(h, "nvinfer_test_plugin_set_mode") : NULL;
    NvInferPlugin *p = NULL;
    CHECK(h && set_mode, "custom op fixture controls");
    if (!h || !set_mode)
        return;
    for (size_t i = 0; i < G_N_ELEMENTS(input); i++)
        input[i] = (float)i + 1.f;
    set_mode(4); /* registered op multiplies by three */
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p) && p, "open custom op plugin");
    if (p) {
        CHECK(nvinfer_plugin_process_tensor(p, input, 0, shape, 4, &output),
              "process registered custom op on actual tensor");
        CHECK(output && output[0] == 3.f && output[191] == 576.f,
              "custom op values returned to inference");
        nvinfer_plugin_close(p);
    }
    set_mode(0);
    dlclose(h);
}

/* The custom op may return the same byte count with a different dtype or
 * noncontiguous view. Neither is a valid dense FP32 provider input. */
static void test_migraphx_rejects_incompatible_outputs(void)
{
    const int64_t expected[2] = {2, 2};
    const size_t same_lengths[2] = {2, 2};
    const size_t wrong_lengths[2] = {1, 4};
    const size_t row_major[2] = {2, 1};
    const size_t transposed[2] = {1, 2};
    CHECK(nvinfer_plugin_dense_fp32_layout(4, same_lengths, row_major, 2, expected, 2),
          "dense FP32 result is accepted");
    CHECK(!nvinfer_plugin_dense_fp32_layout(10, same_lengths, row_major, 2, expected, 2),
          "equal-byte int32 result is rejected");
    CHECK(!nvinfer_plugin_dense_fp32_layout(4, wrong_lengths, row_major, 2, expected, 2),
          "equal-byte wrong dimensions are rejected");
    CHECK(!nvinfer_plugin_dense_fp32_layout(4, same_lengths, transposed, 2, expected, 2),
          "equal-byte transposed view is rejected");
    if (!mgx_lib_present())
        return;
    const float input[4] = {1.f, 2.f, 3.f, 4.f};
    const int64_t shape[2] = {2, 2};
    void *h = dlopen(NVINFER_TEST_PLUGIN_LIB, RTLD_LAZY);
    mode_fn set_mode = h ? (mode_fn)dlsym(h, "nvinfer_test_plugin_set_mode") : NULL;
    CHECK(h && set_mode, "shape fixture controls");
    if (!h || !set_mode)
        return;
    for (int mode = 14; mode <= 16; mode += 2) {
        NvInferPlugin *p = NULL;
        const float *output = input;
        set_mode(mode); /* int32 result, compute error */
        CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p) && p,
              "open incompatible output plugin");
        if (p) {
            CHECK(!nvinfer_plugin_process_tensor(p, input, 0, shape, 2, &output) && !output,
                  "incompatible or failed custom op cannot reach provider");
            nvinfer_plugin_close(p);
        }
    }
    set_mode(0);
    dlclose(h);
}

/* A factory may free its plugin as soon as Destroy returns. Invalid factories
 * must not silently fall through to a standalone enqueue symbol. */
static void test_factory_contract_edges(void)
{
    void *h = dlopen(NVINFER_TEST_PLUGIN_LIB, RTLD_LAZY);
    mode_fn set_mode = h ? (mode_fn)dlsym(h, "nvinfer_test_plugin_set_mode") : NULL;
    hits_fn destroyed = h ? (hits_fn)dlsym(h, "nvinfer_test_plugin_destroy_hits") : NULL;
    reset_fn reset = h ? (reset_fn)dlsym(h, NVINFER_TEST_PLUGIN_RESET_NAME) : NULL;
    NvInferPlugin *p = NULL;
    CHECK(h && set_mode && destroyed && reset, "factory edge fixture controls");
    if (!h || !set_mode || !destroyed || !reset)
        return;
    reset();
    set_mode(5); /* mmap-backed factory/plugin is unmapped by Destroy */
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p) && nvinfer_plugin_loaded(p),
          "dynamic factory loaded");
    nvinfer_plugin_close(p);
    CHECK(destroyed() == 1, "dynamic factory destroyed exactly once");

    set_mode(6); /* Get returns false while standalone Enqueue symbol exists */
    p = NULL;
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p), "false Get handled");
    CHECK(p && !nvinfer_plugin_loaded(p), "false Get cannot fall back to standalone enqueue");
    nvinfer_plugin_close(p);

    set_mode(7); /* Unsupported factory ABI, also with standalone symbol */
    p = NULL;
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p), "bad factory ABI handled");
    CHECK(p && !nvinfer_plugin_loaded(p), "bad factory ABI cannot fall back");
    nvinfer_plugin_close(p);
    CHECK(destroyed() == 2, "rejected factory destroyed exactly once");

    set_mode(11); /* Unsupported plugin ABI after valid factory */
    p = NULL;
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p), "bad plugin ABI handled");
    CHECK(p && !nvinfer_plugin_loaded(p), "bad plugin ABI cannot fall back");
    nvinfer_plugin_close(p);
    CHECK(destroyed() == 3, "bad plugin factory destroyed exactly once");
    set_mode(0);
    dlclose(h);
}

static void test_standalone_fallback_when_get_is_absent(void)
{
    void *h = dlopen(NVINFER_TEST_STANDALONE_LIB, RTLD_LAZY);
    hits_fn hits = h ? (hits_fn)dlsym(h, "nvinfer_test_standalone_hits") : NULL;
    NvInferPlugin *p = NULL;
    const float input[2] = {2.f, 3.f};
    const float *output = NULL;
    const int64_t shape[1] = {2};
    CHECK(h && hits, "standalone fixture loaded");
    if (!h || !hits)
        return;
    CHECK(dlsym(h, NVINFER_TEST_PLUGIN_GET_NAME) == NULL, "standalone fixture has no Get");
    CHECK(nvinfer_plugin_open(NVINFER_TEST_STANDALONE_LIB, &p) && nvinfer_plugin_loaded(p),
          "standalone enqueue selected when Get absent");
    if (p) {
        CHECK(nvinfer_plugin_process_tensor(p, input, 0, shape, 1, &output),
              "standalone callback processes host tensor");
        CHECK(output && output[0] == 4.f && output[1] == 6.f && input[0] == 2.f,
              "standalone callback result and ownership");
        nvinfer_plugin_close(p);
    }
    CHECK(hits() == 1, "standalone callback invoked once");
    dlclose(h);
}

static void test_callback_exceptions_are_contained(void)
{
    void *h = dlopen(NVINFER_TEST_PLUGIN_LIB, RTLD_LAZY);
    mode_fn set_mode = h ? (mode_fn)dlsym(h, "nvinfer_test_plugin_set_mode") : NULL;
    NvInferPlugin *p = NULL;
    CHECK(h && set_mode, "exception fixture controls");
    if (!h || !set_mode)
        return;
    set_mode(12); /* Get throws */
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p), "throwing Get handled");
    CHECK(p && !nvinfer_plugin_loaded(p), "throwing Get is not loaded");
    nvinfer_plugin_close(p);
    set_mode(10); /* create throws */
    p = NULL;
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p), "throwing create handled");
    CHECK(p && !nvinfer_plugin_loaded(p), "throwing create is not loaded");
    nvinfer_plugin_close(p);
    set_mode(8); /* enqueue throws */
    p = NULL;
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p), "throwing enqueue opens");
    if (p) {
        const int64_t shape[1] = {2};
        const float input[2] = {1.f, 2.f};
        const float *output = input;
        CHECK(!nvinfer_plugin_enqueue(p, 0), "throwing enqueue fails safely");
        CHECK(!nvinfer_plugin_process_tensor(p, input, 0, shape, 1, &output) && !output,
              "throwing real tensor callback fails without exposing scratch output");
        nvinfer_plugin_close(p);
    }
    set_mode(13); /* Destroy throws after count increment */
    p = NULL;
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p), "throwing destroy opens");
    nvinfer_plugin_close(p);
    set_mode(9); /* InitializeInputLayers throws */
    p = NULL;
    CHECK(nvinfer_plugin_open(NVINFER_TEST_PLUGIN_LIB, &p), "throwing initializer opens");
    if (p) {
        CHECK(!nvinfer_plugin_init_inputs(p, 1, 8, 8, 3), "throwing initializer fails safely");
        nvinfer_plugin_close(p);
    }
    set_mode(0);
    dlclose(h);
}

/* A real ONNX Add model makes the callback's numerical effect observable in
 * provider output for primary and secondary inference with borrowed inputs. */
static void test_model_output_uses_callback(void)
{
    /* ONNX inference needs the MIGraphX GPU. No-ROCm builds exercise the
     * portable host callback and ABI independently above. */
    if (!mgx_lib_present() || !nvinfer_engine_hip_available())
        return;
    char onnx[512];
    char cwd[1024];
    char dir[] = "/tmp/nvinfer-plugin-model-XXXXXX";
    glob_t matches = {0};
    float input[3 * 8 * 8];
    float before = 0.f, after = 0.f, secondary = 0.f;
    NvInferCfg cfg;
    NvInferEngine *eng = NULL;
    NvDsBatchMeta *batch = NULL;
    NvDsFrameMeta *fm;
    NvDsObjectMeta *obj;
    void *h = NULL;
    mode_fn set_mode;
    FILE *file;
    snprintf(onnx, sizeof onnx, "%s/tests/models/tiny_add.onnx", NVINFER_REPO_ROOT);
    CHECK(access(onnx, R_OK) == 0, "tiny_add model for callback values");
    if (access(onnx, R_OK) != 0 || !getcwd(cwd, sizeof cwd) || !mkdtemp(dir))
        return;
    h = dlopen(NVINFER_TEST_PLUGIN_LIB, RTLD_LAZY);
    set_mode = h ? (mode_fn)dlsym(h, "nvinfer_test_plugin_set_mode") : NULL;
    CHECK(set_mode != NULL, "model fixture mode control");
    if (!set_mode)
        goto done;
    for (size_t i = 0; i < G_N_ELEMENTS(input); i++)
        input[i] = 1.f;
    if (chdir(dir) != 0) {
        CHECK(0, "temporary model output directory");
        goto done;
    }
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, onnx, sizeof cfg.onnx_file);
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PLUGIN_LIB, sizeof cfg.custom_lib_path);
    cfg.network_type = 100;
    cfg.infer_c = 3;
    cfg.infer_h = 8;
    cfg.infer_w = 8;
    cfg.batch_size = 1;
    cfg.dump_output_tensor = TRUE;
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng && strcmp(nvinfer_engine_backend(eng), "migraphx") == 0,
          "host tensor model with plugin");
    if (!eng)
        goto done;
    batch = nvds_create_batch_meta(1);
    fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 8;
    fm->source_frame_height = 8;
    nvds_add_frame_meta_to_batch(batch, fm);
    nvinfer_engine_bind_tensor(eng, input, 0, 3, 8, 8, 0, 0, 8, 8);
    set_mode(0);
    CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch), "baseline host model inference");
    set_mode(1); /* HIP stand-in scales input by two */
    CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch), "scaled host model inference");
    obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->rect_params.left = 0;
    obj->rect_params.top = 0;
    obj->rect_params.width = 8;
    obj->rect_params.height = 8;
    nvds_add_obj_meta_to_frame(fm, obj, NULL);
    CHECK(nvinfer_engine_infer_object(eng, NULL, fm, batch, obj),
          "scaled secondary host model inference");
    CHECK(input[0] == 1.f && input[191] == 1.f, "borrowed producer tensor unchanged");
    CHECK(glob("*_op_tensor.bin", 0, NULL, &matches) == 0 && matches.gl_pathc == 1,
          "model output dump available");
    if (matches.gl_pathc == 1) {
        file = fopen(matches.gl_pathv[0], "rb");
        CHECK(file != NULL, "open model output dump");
        if (file) {
            CHECK(fread(&before, sizeof before, 1, file) == 1, "read baseline output");
            CHECK(fseek(file, sizeof(input) - sizeof(float), SEEK_CUR) == 0, "seek scaled output");
            CHECK(fread(&after, sizeof after, 1, file) == 1, "read scaled output");
            CHECK(fseek(file, sizeof(input) - sizeof(float), SEEK_CUR) == 0,
                  "seek secondary output");
            CHECK(fread(&secondary, sizeof secondary, 1, file) == 1, "read secondary output");
            fclose(file);
        }
        CHECK(fabsf(before) > 0.01f && fabsf(after - 2.f * before) < 0.01f &&
                  fabsf(secondary - after) < 0.01f,
              "primary and secondary provider outputs use plugin values");
    }
done:
    for (size_t i = 0; i < matches.gl_pathc; i++)
        unlink(matches.gl_pathv[i]);
    globfree(&matches);
    if (eng)
        nvinfer_engine_close(eng);
    if (batch)
        nvds_destroy_batch_meta(batch);
    if (set_mode)
        set_mode(0);
    if (h)
        dlclose(h);
    if (chdir(cwd) == 0) {
        char path[1200];
        snprintf(path, sizeof path, "%s/ip_tensor_dump.bin", dir);
        unlink(path);
        rmdir(dir);
    }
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
    test_tensor_callback_and_lifecycle();
    test_callback_failures_stop_inference();
    test_secondary_plugin_is_invoked();
    test_migraphx_custom_op_values();
    test_migraphx_rejects_incompatible_outputs();
    test_factory_contract_edges();
    test_standalone_fallback_when_get_is_absent();
    test_callback_exceptions_are_contained();
    test_model_output_uses_callback();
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
