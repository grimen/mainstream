/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvinfer × MIGraphX functional tests.
 * dlopen libmigraphx_c at runtime; do NOT link it (cpu-ci has no MIGraphX).
 * tiny_add.onnx is the always-on smoke; the NOTES.md 4-model matrix is NOT RUN
 * when weights are absent (do not download).
 */
#include <dlfcn.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gstnvinfer.h"
#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "provider.h"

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

static int file_exists(const char *p)
{
    struct stat st;
    return p && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static void *load_mgx(void)
{
    static const char *cands[] = {"libmigraphx_c.so", "/opt/rocm/lib/libmigraphx_c.so",
                                  "/opt/rocm/lib/libmigraphx_c.so.3", NULL};
    const char *env = getenv("MIGRAPHX_LIB");
    if (env && env[0]) {
        void *h = dlopen(env, RTLD_LAZY | RTLD_LOCAL);
        if (h)
            return h;
    }
    for (int i = 0; cands[i]; i++) {
        void *h = dlopen(cands[i], RTLD_LAZY | RTLD_LOCAL);
        if (h)
            return h;
    }
    return NULL;
}

static int find_model(char *out, size_t n, const char *const *names)
{
    const char *roots[4];
    roots[0] = getenv("MAINSTREAM_MODELS_DIR");
    roots[1] = NVINFER_REPO_ROOT "/tests/models";
    roots[2] = NVINFER_REPO_ROOT "/docs/research/inference/models";
    roots[3] = NULL;
    for (int r = 0; r < 3; r++) {
        if (!roots[r] || !roots[r][0])
            continue;
        for (int i = 0; names[i]; i++) {
            snprintf(out, n, "%s/%s", roots[r], names[i]);
            if (file_exists(out))
                return 1;
        }
    }
    return 0;
}

static void wait_eos(GstElement *pipe, const char *tag)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, tag);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 120 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    CHECK(msg != NULL, tag);
    if (msg) {
        if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *e = NULL;
            gchar *dbg = NULL;
            gst_message_parse_error(msg, &e, &dbg);
            fprintf(stderr, "%s error: %s (%s)\n", tag, e ? e->message : "?", dbg ? dbg : "");
            g_clear_error(&e);
            g_free(dbg);
            CHECK(0, tag);
        }
        else {
            CHECK(GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, tag);
        }
        gst_message_unref(msg);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
}

static void test_tiny_add_engine(const char *onnx)
{
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, onnx, sizeof cfg.onnx_file);
    cfg.network_type = 100;
    cfg.network_mode = 0;
    cfg.infer_c = 3;
    cfg.infer_h = 8;
    cfg.infer_w = 8;
    cfg.batch_size = 1;
    NvInferEngine *eng = nvinfer_engine_open(&cfg);
    CHECK(eng != NULL, "engine_open tiny_add");
    CHECK(nvinfer_engine_ready(eng), "engine ready");
    CHECK(nvinfer_engine_backend(eng) && strcmp(nvinfer_engine_backend(eng), "migraphx") == 0,
          "backend migraphx");
    nvinfer_engine_close(eng);
}

static void test_tiny_add_element(const char *onnx)
{
    char dir[] = "/tmp/nvinfer-fn-XXXXXX";
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        g_fail++;
        return;
    }
    char cfg[256];
    snprintf(cfg, sizeof cfg, "%s/tiny.txt", dir);
    FILE *f = fopen(cfg, "w");
    CHECK(f != NULL, "tiny cfg");
    if (!f)
        return;
    fprintf(f,
            "[property]\n"
            "gpu-id=0\n"
            "onnx-file=%s\n"
            "batch-size=1\n"
            "network-mode=0\n"
            "network-type=100\n"
            "infer-dims=3;8;8\n"
            "gie-unique-id=1\n"
            "interval=0\n",
            onnx);
    fclose(f);

    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=2 pattern=ball ! "
             "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
             "nvinfer name=pgie config-file-path=%s ! fakesink sync=false",
             cfg);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "tiny_add pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    wait_eos(pipe, "tiny_add nvinfer EOS");
    gst_object_unref(pipe);
}

/* Exercise the YAML config path with a real MIGraphX model. A parsed model
 * must open as an engine before EOS, so dummy passthrough cannot mask it. */
static void test_tiny_add_yaml_element(const char *onnx)
{
    char dir[] = "/tmp/nvinfer-yaml-fn-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp YAML functional");
    char path[256];
    snprintf(path, sizeof path, "%s/tiny.yml", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "open tiny YAML");
    if (!f)
        return;
    fprintf(f,
            "property:\n"
            "  onnx-file: %s\n"
            "  batch-size: 1\n"
            "  network-mode: 0\n"
            "  network-type: 100\n"
            "  infer-dims: 3;8;8\n"
            "  gie-unique-id: 1\n",
            onnx);
    fclose(f);

    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    GError *err = NULL;
    gboolean parsed = nvinfer_cfg_parse_ini(&cfg, path, &err);
    CHECK(parsed && !err, "tiny YAML parsed");
    if (parsed) {
        NvInferEngine *eng = nvinfer_engine_open(&cfg);
        CHECK(eng && nvinfer_engine_ready(eng), "YAML model opens MIGraphX engine");
        nvinfer_engine_close(eng);
    }
    g_clear_error(&err);
    nvinfer_cfg_clear(&cfg);

    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=2 pattern=ball ! "
             "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
             "nvinfer config-file-path=%s ! fakesink sync=false",
             path);
    GstElement *pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "tiny YAML pipeline");
    if (pipe) {
        wait_eos(pipe, "tiny YAML nvinfer EOS");
        gst_object_unref(pipe);
    }
    g_clear_error(&err);
    unlink(path);
    rmdir(dir);
}

static void test_provider_smoke(const char *onnx)
{
    ProviderConfig cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.model_path = onnx;
    cfg.precision = NV_PROV_FP32;
    ProviderCtx *ctx = NULL;
    CHECK(provider_create(&cfg, NV_PROV_MIGRAPHX, &ctx) == NV_PROV_OK, "provider_create");
    CHECK(provider_create(&cfg, NV_PROV_TENSORRT, &ctx) == NV_PROV_ERR_UNSUPPORTED,
          "TRT still rejected");
    if (ctx)
        provider_destroy(ctx);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    const int strict_hardware = getenv("NVINFER_STRICT_HARDWARE") != NULL;
    const int strict_matrix = getenv("MAINSTREAM_STRICT_MATRIX") &&
                              strcmp(getenv("MAINSTREAM_STRICT_MATRIX"), "0") != 0;
    const int strict = strict_hardware || strict_matrix;
    if (getenv("NVINFER_FORCE_SKIP")) {
        if (strict) {
            fprintf(stderr, "FAIL: strict nvinfer gate cannot skip MIGraphX\n");
            return 1;
        }
        printf("SKIP: libmigraphx_c.so not found (cpu-ci / no MIGraphX)\n");
        return 0;
    }
    void *h = load_mgx();
    if (!h) {
        if (strict) {
            fprintf(stderr, "FAIL: libmigraphx_c.so not found for strict nvinfer gate\n");
            return 1;
        }
        printf("SKIP: libmigraphx_c.so not found (cpu-ci / no MIGraphX)\n");
        return 0;
    }
    dlclose(h);

    CHECK(gst_nvinfer_register(NULL), "register");

    char tiny[512];
    snprintf(tiny, sizeof tiny, "%s/tests/models/tiny_add.onnx", NVINFER_REPO_ROOT);
    if (!file_exists(tiny)) {
        fprintf(stderr, "FAIL: tiny_add.onnx missing at %s\n", tiny);
        return 1;
    }
    test_provider_smoke(tiny);
    test_tiny_add_engine(tiny);
    test_tiny_add_element(tiny);
    test_tiny_add_yaml_element(tiny);

    struct {
        const char *slot;
        const char *const names[4];
        int height, width, network_type;
    } mx[] = {
        {"Primary detector", {"yolov8s.onnx", "yolov8n.onnx", "yolo11n.onnx", NULL}, 640, 640, 0},
        {"Secondary classifier", {"resnet50-v2-7.onnx", "resnet50.onnx", NULL, NULL}, 224, 224, 1},
        {"Segmentation", {"yolov8n-seg.onnx", "yolo11n-seg.onnx", NULL, NULL}, 640, 640, 2},
        {"PeopleNet-like detector",
         {"person-detection-retail-0013.onnx", "person-detection.onnx", NULL, NULL},
         320, 544, 100},
    };
    for (int i = 0; i < 4; i++) {
        char path[512];
        if (!find_model(path, sizeof path, mx[i].names)) {
            printf("matrix[%s]: NOT RUN (model absent)\n", mx[i].slot);
            if (strict_matrix)
                g_fail++;
            continue;
        }
        printf("matrix[%s]: found %s\n", mx[i].slot, path);
        char dir[] = "/tmp/nvinfer-mx-XXXXXX";
        if (!mkdtemp(dir)) {
            perror("mkdtemp");
            g_fail++;
            continue;
        }
        char cfg[256];
        snprintf(cfg, sizeof cfg, "%s/m.txt", dir);
        FILE *f = fopen(cfg, "w");
        if (!f) {
            perror("fopen matrix config");
            g_fail++;
            continue;
        }
        fprintf(f,
                "[property]\n"
                "onnx-file=%s\n"
                "batch-size=1\n"
                "network-mode=2\n"
                "network-type=%d\n"
                "num-detected-classes=80\n"
                "infer-dims=3;%d;%d\n"
                "gie-unique-id=1\n"
                "cluster-mode=2\n"
                "\n"
                "[class-attrs-all]\n"
                "pre-cluster-threshold=0.25\n"
                "nms-iou-threshold=0.45\n"
                "topk=20\n",
                path, mx[i].network_type, mx[i].height, mx[i].width);
        fclose(f);
        NvInferCfg parsed;
        nvinfer_cfg_init(&parsed);
        GError *cfg_err = NULL;
        if (!nvinfer_cfg_parse_ini(&parsed, cfg, &cfg_err)) {
            fprintf(stderr, "matrix[%s] config: %s\n", mx[i].slot,
                    cfg_err ? cfg_err->message : "unknown parse failure");
            g_clear_error(&cfg_err);
            nvinfer_cfg_clear(&parsed);
            g_fail++;
            continue;
        }
        setenv("MAINSTREAM_MXR_CACHE", dir, 1);
        NvInferEngine *engine = nvinfer_engine_open(&parsed);
        if (!nvinfer_engine_ready(engine) || !nvinfer_engine_backend(engine) ||
            strcmp(nvinfer_engine_backend(engine), "migraphx") != 0) {
            fprintf(stderr, "matrix[%s]: MIGraphX backend did not compile model\n", mx[i].slot);
            g_fail++;
            nvinfer_engine_close(engine);
            nvinfer_cfg_clear(&parsed);
            unsetenv("MAINSTREAM_MXR_CACHE");
            continue;
        }
        nvinfer_engine_close(engine);
        nvinfer_cfg_clear(&parsed);
        char launch[1024];
        snprintf(launch, sizeof launch,
                 "videotestsrc num-buffers=1 pattern=ball ! "
                 "video/x-raw,format=NV12,width=640,height=640,framerate=5/1 ! "
                 "nvinfer config-file-path=%s ! fakesink sync=false",
                 cfg);
        GError *err = NULL;
        GstElement *pipe = gst_parse_launch(launch, &err);
        if (!pipe) {
            fprintf(stderr, "matrix parse: %s\n", err ? err->message : "?");
            g_clear_error(&err);
            g_fail++;
            unsetenv("MAINSTREAM_MXR_CACHE");
            continue;
        }
        wait_eos(pipe, mx[i].slot);
        gst_object_unref(pipe);
        unsetenv("MAINSTREAM_MXR_CACHE");
    }

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinfer_functional: all checks passed\n");
    return 0;
}
