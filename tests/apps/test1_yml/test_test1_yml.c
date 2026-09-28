/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * deepstream-test1 shape driven by NvDsYamlParser (frozen nvds_yml_parser.h).
 *
 * Contract (DS test1 app YAML groups + parser header), not hardcoded
 * g_object_set for mux/gie/osd/sink:
 *
 *   nvds_parse_streammux / nvds_parse_gie / nvds_parse_osd / nvds_parse_fake_sink
 *   videotestsrc → nvstreammux → nvinfer → nvdsosd → nvvideoconvert → fakesink
 *
 * Dummy: PLAYING → EOS; mux width/height/batch-size and nvinfer
 * config-file-path match the YAML.
 * YOLO: SKIP without yolo11n.onnx / libmigraphx_c.
 */
#include <dlfcn.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nvds_yml_parser.h"

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif
#ifndef TEST1_YML_REPO_ROOT
#define TEST1_YML_REPO_ROOT "."
#endif

#define FRAME_W 320
#define FRAME_H 240

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static int file_exists(const char *p)
{
    struct stat st;
    return p && stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static void try_load(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s.so", GST_PLUGIN_DIR, name);
    GError *err = NULL;
    GstPlugin *p = gst_plugin_load_file(path, &err);
    if (!p) {
        fprintf(stderr, "load %s: %s\n", path, err ? err->message : "?");
        g_clear_error(&err);
        g_fail++;
        return;
    }
    gst_object_unref(p);
}

static int find_onnx(char *out, size_t n)
{
    static const char *names[] = {"yolo11n.onnx", NULL};
    const char *roots[] = {
        getenv("MAINSTREAM_MODELS_DIR"),
        TEST1_YML_REPO_ROOT "/tests/models",
        TEST1_YML_REPO_ROOT "/docs/research/inference/models",
        TEST1_YML_REPO_ROOT "/../mainstream-models/docs/research/inference/models",
    };
    for (size_t r = 0; r < sizeof roots / sizeof roots[0]; r++) {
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

static int have_migraphx(void)
{
    const char *env = getenv("MIGRAPHX_LIB");
    const char *cands[] = {env, "libmigraphx_c.so", "/opt/rocm/lib/libmigraphx_c.so",
                           "/opt/rocm/lib/libmigraphx_c.so.3"};
    for (size_t i = 0; i < sizeof cands / sizeof cands[0]; i++) {
        if (!cands[i] || !cands[i][0])
            continue;
        void *h = dlopen(cands[i], RTLD_LAZY);
        if (h) {
            dlclose(h);
            return 1;
        }
    }
    return 0;
}

static void write_pgie_dummy(const char *path)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "dummy pgie");
    if (!f)
        return;
    fputs("[property]\n"
          "gpu-id=0\n"
          "batch-size=1\n"
          "network-mode=0\n"
          "network-type=0\n"
          "infer-dims=3;640;640\n"
          "gie-unique-id=1\n"
          "interval=0\n"
          "process-mode=1\n",
          f);
    fclose(f);
}

static void write_pgie_yolo(const char *path, const char *onnx, const char *labels)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "yolo pgie");
    if (!f)
        return;
    fprintf(f,
            "[property]\n"
            "gpu-id=0\n"
            "net-scale-factor=0.00392156862745098\n"
            "model-color-format=0\n"
            "onnx-file=%s\n"
            "infer-dims=3;640;640\n"
            "batch-size=1\n"
            "labelfile-path=%s\n"
            "network-mode=0\n"
            "num-detected-classes=80\n"
            "gie-unique-id=1\n"
            "network-type=0\n"
            "cluster-mode=2\n"
            "maintain-aspect-ratio=1\n"
            "symmetric-padding=1\n"
            "process-mode=1\n"
            "\n[class-attrs-all]\n"
            "pre-cluster-threshold=0.10\n"
            "nms-iou-threshold=0.45\n"
            "topk=20\n",
            onnx, labels);
    fclose(f);
}

static void write_app_yml(const char *path, const char *pgie)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "app yml");
    if (!f)
        return;
    fprintf(f,
            "streammux:\n"
            "  batch-size: 1\n"
            "  width: %d\n"
            "  height: %d\n"
            "  batched-push-timeout: 40000\n"
            "primary-gie:\n"
            "  plugin-type: 0\n"
            "  unique-id: 1\n"
            "  config-file-path: %s\n"
            "osd:\n"
            "  process-mode: 0\n"
            "  display-text: true\n"
            "  display-bbox: true\n"
            "sink:\n"
            "  sync: false\n",
            FRAME_W, FRAME_H, pgie);
    fclose(f);
}

static void write_labels(const char *path)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "labels");
    if (!f)
        return;
    fputs("person\n", f);
    for (int i = 1; i < 80; i++)
        fprintf(f, "cls%d\n", i);
    fclose(f);
}

static GstElement *make_pipe(void)
{
    GError *err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc name=src num-buffers=4 pattern=ball ! "
                         "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! "
                         "nvstreammux name=mux ! "
                         "nvinfer name=pgie ! "
                         "nvdsosd name=osd ! "
                         "nvvideoconvert ! "
                         "fakesink name=sink",
                         &err);
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        CHECK(0, "parse test1-yml pipeline");
    }
    return pipe;
}

static void apply_and_check(GstElement *pipe, gchar *yml, const char *pgie_path)
{
    GstElement *mux = gst_bin_get_by_name(GST_BIN(pipe), "mux");
    GstElement *pgie = gst_bin_get_by_name(GST_BIN(pipe), "pgie");
    GstElement *osd = gst_bin_get_by_name(GST_BIN(pipe), "osd");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    CHECK(mux && pgie && osd && sink, "named elements");
    if (!mux || !pgie || !osd || !sink)
        return;

    NvDsGieType t = NVDS_GIE_PLUGIN_INFER_SERVER;
    CHECK(nvds_parse_gie_type(&t, yml, "primary-gie") == NVDS_YAML_PARSER_SUCCESS, "gie_type");
    CHECK(t == NVDS_GIE_PLUGIN_INFER, "plugin-type 0 → nvinfer");
    CHECK(nvds_parse_streammux(mux, yml, "streammux") == NVDS_YAML_PARSER_SUCCESS, "parse mux");
    CHECK(nvds_parse_gie(pgie, yml, "primary-gie") == NVDS_YAML_PARSER_SUCCESS, "parse gie");
    CHECK(nvds_parse_osd(osd, yml, "osd") == NVDS_YAML_PARSER_SUCCESS, "parse osd");
    CHECK(nvds_parse_fake_sink(sink, yml, "sink") == NVDS_YAML_PARSER_SUCCESS, "parse sink");

    guint w = 0, h = 0, bs = 0, uid = 0;
    gint timeout = 0;
    gchar *cfg = NULL;
    gboolean disp = FALSE, sync = TRUE;
    gint process = -1;
    g_object_get(mux, "width", &w, "height", &h, "batch-size", &bs, "batched-push-timeout",
                 &timeout, NULL);
    g_object_get(pgie, "unique-id", &uid, "config-file-path", &cfg, NULL);
    g_object_get(osd, "process-mode", &process, "display-text", &disp, NULL);
    g_object_get(sink, "sync", &sync, NULL);
    CHECK(w == FRAME_W && h == FRAME_H, "mux width/height from YAML");
    CHECK(bs == 1, "mux batch-size from YAML");
    CHECK(timeout == 40000, "mux batched-push-timeout from YAML");
    CHECK(uid == 1, "nvinfer unique-id from YAML");
    CHECK(cfg && strstr(cfg, pgie_path) != NULL, "nvinfer config-file-path from YAML");
    CHECK(process == 0, "osd process-mode from YAML");
    CHECK(disp == TRUE, "osd display-text from YAML");
    CHECK(sync == FALSE, "fakesink sync from YAML");
    g_free(cfg);
    gst_object_unref(mux);
    gst_object_unref(pgie);
    gst_object_unref(osd);
    gst_object_unref(sink);
}

static void run_eos(GstElement *pipe, GstClockTime wait)
{
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
    if (sr == GST_STATE_CHANGE_FAILURE)
        return;
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg = gst_bus_timed_pop_filtered(bus, wait, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    CHECK(msg != NULL, "bus message");
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *err = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &err, &dbg);
        fprintf(stderr, "ERROR: %s %s\n", err ? err->message : "?", dbg ? dbg : "");
        g_clear_error(&err);
        g_free(dbg);
        CHECK(0, "pipeline ERROR");
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS");
    }
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    gst_element_set_state(pipe, GST_STATE_NULL);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    const char *mode = argc > 1 ? argv[1] : "dummy";
    try_load("gstnvvideoconvert");
    try_load("gstnvmultistream");
    try_load("gstnvinfer");
    try_load("gstnvdsosd");

    char tmpl[] = "/tmp/test1-yml-XXXXXX";
    char *dir = mkdtemp(tmpl);
    CHECK(dir != NULL, "mkdtemp");
    if (!dir)
        return 1;
    char pgie[256], yml[256], labels[256];
    snprintf(pgie, sizeof pgie, "%s/pgie.txt", dir);
    snprintf(yml, sizeof yml, "%s/dstest1.yml", dir);
    snprintf(labels, sizeof labels, "%s/labels.txt", dir);

    if (strcmp(mode, "yolo") == 0) {
        char onnx[512];
        if (!find_onnx(onnx, sizeof onnx) || !have_migraphx()) {
            printf("SKIP no yolo11n.onnx or libmigraphx_c\n");
            return 0;
        }
        write_labels(labels);
        write_pgie_yolo(pgie, onnx, labels);
        write_app_yml(yml, pgie);
        printf("test1_yml yolo: %s\n", onnx);
        GstElement *pipe = make_pipe();
        if (pipe) {
            apply_and_check(pipe, yml, pgie);
            run_eos(pipe, 600 * GST_SECOND);
            gst_object_unref(pipe);
        }
        if (g_fail) {
            fprintf(stderr, "%d FAIL\n", g_fail);
            return 1;
        }
        printf("test1_yml yolo: ok\n");
        return 0;
    }

    write_pgie_dummy(pgie);
    write_app_yml(yml, pgie);
    GstElement *pipe = make_pipe();
    if (pipe) {
        apply_and_check(pipe, yml, pgie);
        run_eos(pipe, 60 * GST_SECOND);
        gst_object_unref(pipe);
    }
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("test1_yml dummy: ok\n");
    return 0;
}
