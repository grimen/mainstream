/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live ONNX path for nvinferserver.
 *
 * Contract: packet #194 — ONNX Runtime if pkg-config finds it, else
 * InferenceProvider MIGraphX (dlopen libmigraphx_c, never link it).
 * Not TensorRT. SKIP without ORT and without libmigraphx_c.
 *
 * tiny_add.onnx is the always-on smoke (same fixture as nvinfer).
 * Success: PLAYING→EOS and NvDsInferTensorMeta (or NvDsObjectMeta) attached.
 */
#include <dlfcn.h>
#include <gst/gst.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gstnvdsinfer.h"
#include "gstnvdsmeta.h"
#include "gstnvinferserver.h"
#include "nvdsmeta.h"
#include "nvinferserver_engine.h"

#ifndef NVINFERSERVER_REPO_ROOT
#define NVINFERSERVER_REPO_ROOT "."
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

static int ort_pkg_present(void)
{
#ifdef MAINSTREAM_HAVE_ORT
    return 1;
#else
    return 0;
#endif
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

typedef struct {
    int tensors;
    int objs;
} LiveAcc;

static GstPadProbeReturn count_live(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    LiveAcc *acc = (LiveAcc *)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (GList *f = batch->frame_meta_list; f; f = f->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)f->data;
        if (!fm)
            continue;
        for (GList *o = fm->obj_meta_list; o; o = o->next) {
            if (o->data)
                acc->objs++;
        }
        for (GList *u = fm->frame_user_meta_list; u; u = u->next) {
            NvDsUserMeta *um = (NvDsUserMeta *)u->data;
            if (um && um->base_meta.meta_type == NVDSINFER_TENSOR_OUTPUT_META)
                acc->tensors++;
        }
    }
    return GST_PAD_PROBE_OK;
}

static void test_tiny_add_engine(const char *onnx)
{
    NvInferServerCfg cfg;
    nvinferserver_cfg_init(&cfg);
    g_strlcpy(cfg.onnx_file, onnx, sizeof cfg.onnx_file);
    cfg.network_type = NVINFERSERVER_NET_OTHER;
    cfg.output_tensor_meta = TRUE;
    cfg.infer_c = 3;
    cfg.infer_h = 8;
    cfg.infer_w = 8;
    cfg.batch_size = 1;
    NvInferServerEngine *eng = nvinferserver_engine_open(&cfg);
    CHECK(eng != NULL, "engine_open tiny_add");
    CHECK(nvinferserver_engine_ready(eng), "engine ready");
    const char *be = nvinferserver_engine_backend(eng);
    CHECK(be && (strcmp(be, "migraphx") == 0 || strcmp(be, "ort") == 0), "backend ort or migraphx");
    CHECK(strcmp(be, "tensorrt") != 0, "not TensorRT");
    nvinferserver_engine_close(eng);
}

static void test_tiny_add_element(const char *onnx)
{
    char dir[] = "/tmp/nvinferserver-fn-XXXXXX";
    if (!mkdtemp(dir)) {
        perror("mkdtemp");
        g_fail++;
        return;
    }
    char cfg[256];
    snprintf(cfg, sizeof cfg, "%s/tiny.yaml", dir);
    FILE *f = fopen(cfg, "w");
    CHECK(f != NULL, "tiny yaml");
    if (!f)
        return;
    fprintf(f,
            "infer_config:\n"
            "  unique_id: 1\n"
            "  gpu_ids: [0]\n"
            "  max_batch_size: 1\n"
            "  onnx: %s\n"
            "  backend:\n"
            "    inputs:\n"
            "      - name: A\n"
            "        dims: [3, 8, 8]\n"
            "input_control:\n"
            "  process_mode: PROCESS_MODE_FULL_FRAME\n"
            "  interval: 0\n"
            "output_control:\n"
            "  output_tensor_meta: true\n",
            onnx);
    fclose(f);

    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=2 pattern=ball ! "
             "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
             "nvinferserver name=pgie config-file-path=%s ! fakesink name=sink sync=false",
             cfg);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "tiny_add pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    GstPad *sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    LiveAcc acc = {0, 0};
    if (sinkpad)
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_live, &acc, NULL);
    wait_eos(pipe, "tiny_add nvinferserver EOS");
    CHECK(acc.tensors > 0 || acc.objs > 0, "tiny ONNX attached tensor or object meta");
    if (sinkpad)
        gst_object_unref(sinkpad);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (getenv("NVINFERSERVER_FORCE_SKIP")) {
        printf("SKIP: ONNX Runtime / libmigraphx_c.so not found (cpu-ci)\n");
        return 0;
    }
    void *h = load_mgx();
    if (!h && !ort_pkg_present()) {
        printf("SKIP: ONNX Runtime / libmigraphx_c.so not found (cpu-ci / no MIGraphX)\n");
        return 0;
    }
    if (h)
        dlclose(h);

    CHECK(gst_nvinferserver_register(NULL), "register");

    char tiny[512];
    snprintf(tiny, sizeof tiny, "%s/tests/models/tiny_add.onnx", NVINFERSERVER_REPO_ROOT);
    if (!file_exists(tiny)) {
        fprintf(stderr, "FAIL: tiny_add.onnx missing at %s\n", tiny);
        return 1;
    }
    test_tiny_add_engine(tiny);
    test_tiny_add_element(tiny);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinferserver_live: all checks passed\n");
    return 0;
}
