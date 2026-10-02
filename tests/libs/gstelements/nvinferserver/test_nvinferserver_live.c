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
#include <gst/video/video.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gstnvdsinfer.h"
#include "gstnvdsmeta.h"
#include "gstnvinferserver.h"
#include "nvdsmeta.h"
#include "nvinferserver_cfg.h"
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
    CHECK(be && (strcmp(be, "migraphx") == 0 || strcmp(be, "ort") == 0 ||
                 strcmp(be, "ort-migraphx") == 0),
          "backend ort or migraphx");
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

/* 8x8 NCHW slot of one red texel. tiny_add does not move that index. */
#define CLS_HOT_X 3
#define CLS_HOT_Y 5
#define CLS_HOT_LINE ((CLS_HOT_Y) * 8 + (CLS_HOT_X))
#define CLS_NLABELS (3 * 8 * 8)

static int write_cls_labels(const char *path)
{
    FILE *f = fopen(path, "w");
    int i;
    if (!f)
        return -1;
    for (i = 0; i < CLS_NLABELS; i++) {
        if (i == 0)
            fprintf(f, "origin\n");
        else if (i == CLS_HOT_LINE)
            fprintf(f, "texel-3-5\n");
        else
            fprintf(f, "pad-%d\n", i);
    }
    fclose(f);
    return 0;
}

static int write_cls_cfg(const char *path, const char *onnx, const char *labels, int tensor_meta)
{
    FILE *f = fopen(path, "w");
    if (!f)
        return -1;
    fprintf(f,
            "infer_config:\n"
            "  unique_id: 9\n"
            "  gpu_ids: [0]\n"
            "  max_batch_size: 1\n"
            "  onnx: %s\n"
            "  backend:\n"
            "    inputs:\n"
            "      - name: A\n"
            "        dims: [3, 8, 8]\n"
            "postprocess:\n"
            "  labelfile_path: %s\n"
            "  num_detected_classes: 4\n"
            "  classification:\n"
            "input_control:\n"
            "  process_mode: PROCESS_MODE_FULL_FRAME\n"
            "output_control:\n"
            "  output_tensor_meta: %s\n",
            onnx, labels, tensor_meta ? "true" : "false");
    fclose(f);
    return 0;
}

static int count_tensor_meta(NvDsFrameMeta *fm)
{
    int n = 0;
    for (GList *u = fm->frame_user_meta_list; u; u = u->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)u->data;
        if (um && um->base_meta.meta_type == NVDSINFER_TENSOR_OUTPUT_META)
            n++;
    }
    return n;
}

static const char *classifier_result_label(NvDsFrameMeta *fm)
{
    for (GList *o = fm->obj_meta_list; o; o = o->next) {
        NvDsObjectMeta *obj = (NvDsObjectMeta *)o->data;
        if (!obj)
            continue;
        for (GList *c = obj->classifier_meta_list; c; c = c->next) {
            NvDsClassifierMeta *cm = (NvDsClassifierMeta *)c->data;
            NvDsLabelInfo *li;
            if (!cm || !cm->label_info_list)
                continue;
            li = (NvDsLabelInfo *)cm->label_info_list->data;
            if (li && li->result_label[0])
                return li->result_label;
        }
    }
    return NULL;
}

/* Fill an 8x8 RGBA frame, run the parsed engine, copy the attached label. */
static void infer_hot_texel(NvInferServerEngine *eng, int hot_x, int hot_y, int *tensors,
                            char *label, size_t label_n)
{
    GstVideoInfo info;
    GstBuffer *buf;
    GstVideoFrame vf;
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    const char *lab;
    label[0] = 0;
    *tensors = -1;
    gst_video_info_init(&info);
    if (!gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 8, 8)) {
        CHECK(0, "rgba video info");
        return;
    }
    buf = gst_buffer_new_allocate(NULL, GST_VIDEO_INFO_SIZE(&info), NULL);
    CHECK(buf != NULL, "rgba buffer");
    if (!buf)
        return;
    if (!gst_video_frame_map(&vf, &info, buf, GST_MAP_READWRITE)) {
        CHECK(0, "map rgba");
        gst_buffer_unref(buf);
        return;
    }
    {
        int stride = (int)GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0);
        guint8 *base = GST_VIDEO_FRAME_PLANE_DATA(&vf, 0);
        for (int y = 0; y < 8; y++) {
            guint8 *row = base + (size_t)y * (size_t)stride;
            for (int x = 0; x < 8; x++) {
                guint8 *px = row + x * 4;
                px[0] = px[1] = px[2] = 0;
                px[3] = 255;
            }
        }
        if (hot_x >= 0 && hot_y >= 0) {
            guint8 *px = base + (size_t)hot_y * (size_t)stride + hot_x * 4;
            px[0] = 255;
        }
    }
    batch = nvds_create_batch_meta(1);
    CHECK(batch != NULL, "batch meta");
    fm = batch ? nvds_acquire_frame_meta_from_pool(batch) : NULL;
    CHECK(fm != NULL, "frame meta");
    if (fm) {
        fm->source_frame_width = 8;
        fm->source_frame_height = 8;
        nvds_add_frame_meta_to_batch(batch, fm);
        CHECK(nvinferserver_engine_infer_frame(eng, &vf, fm, batch), "infer_frame");
        *tensors = count_tensor_meta(fm);
        lab = classifier_result_label(fm);
        if (lab)
            g_strlcpy(label, lab, label_n);
    }
    if (batch)
        nvds_destroy_batch_meta(batch);
    gst_video_frame_unmap(&vf);
    gst_buffer_unref(buf);
}

static void expect_label(const char *got, const char *want, const char *msg)
{
    if (!got || strcmp(got, want) != 0) {
        fprintf(stderr, "FAIL %s:%d: %s got '%s' want '%s'\n", __FILE__, __LINE__, msg,
                got && got[0] ? got : "(none)", want);
        g_fail++;
    }
}

static void test_tensor_flag_and_classifier_label(const char *onnx)
{
    char dir[] = "/tmp/nvinferserver-cls-XXXXXX";
    char labels[512], cfg_off[512], cfg_on[512];
    NvInferServerCfg cfg;
    NvInferServerEngine *eng;
    int tensors = -1;
    char lab[128];
    if (!mkdtemp(dir)) {
        perror("mkdtemp cls");
        g_fail++;
        return;
    }
    snprintf(labels, sizeof labels, "%s/labels.txt", dir);
    snprintf(cfg_off, sizeof cfg_off, "%s/off.yaml", dir);
    snprintf(cfg_on, sizeof cfg_on, "%s/on.yaml", dir);
    CHECK(write_cls_labels(labels) == 0, "write labels");
    CHECK(write_cls_cfg(cfg_off, onnx, labels, 0) == 0, "write cfg off");
    CHECK(write_cls_cfg(cfg_on, onnx, labels, 1) == 0, "write cfg on");

    nvinferserver_cfg_init(&cfg);
    CHECK(nvinferserver_cfg_parse(&cfg, cfg_off, NULL), "parse tensor-meta false");
    CHECK(cfg.output_tensor_meta == FALSE, "cfg output_tensor_meta false");
    CHECK(cfg.network_type == NVINFERSERVER_NET_CLASSIFIER, "cfg classification");
    CHECK(cfg.num_detected_classes == 4, "cfg num_detected_classes");
    CHECK(cfg.labelfile_path[0] && strstr(cfg.labelfile_path, "labels.txt"), "cfg labelfile_path");
    eng = nvinferserver_engine_open(&cfg);
    CHECK(eng && nvinferserver_engine_ready(eng), "engine classification");
    if (eng && nvinferserver_engine_ready(eng)) {
        infer_hot_texel(eng, 0, 0, &tensors, lab, sizeof lab);
        CHECK(tensors == 0, "false flag does not attach tensor meta");
        expect_label(lab, "origin", "argmax label for texel 0,0");
        infer_hot_texel(eng, CLS_HOT_X, CLS_HOT_Y, &tensors, lab, sizeof lab);
        CHECK(tensors == 0, "false flag stays off on the next frame");
        expect_label(lab, "texel-3-5", "argmax label for texel 3,5");
    }
    nvinferserver_engine_close(eng);

    nvinferserver_cfg_clear(&cfg);
    nvinferserver_cfg_init(&cfg);
    CHECK(nvinferserver_cfg_parse(&cfg, cfg_on, NULL), "parse tensor-meta true");
    CHECK(cfg.output_tensor_meta == TRUE, "cfg output_tensor_meta true");
    eng = nvinferserver_engine_open(&cfg);
    CHECK(eng && nvinferserver_engine_ready(eng), "engine tensor meta on");
    if (eng && nvinferserver_engine_ready(eng)) {
        infer_hot_texel(eng, CLS_HOT_X, CLS_HOT_Y, &tensors, lab, sizeof lab);
        CHECK(tensors > 0, "true flag attaches tensor meta");
        expect_label(lab, "texel-3-5", "label still attached when tensor meta is on");
    }
    nvinferserver_engine_close(eng);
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
    test_tensor_flag_and_classifier_label(tiny);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinferserver_live: all checks passed\n");
    return 0;
}
