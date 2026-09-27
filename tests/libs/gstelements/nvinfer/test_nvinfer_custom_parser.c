/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Custom bbox parser contract (issue #192 / nvinfer-custom-parser).
 *
 * Derived from includes/nvdsinfer_custom_impl.h NvDsInferParseCustomFunc
 * and nvinfer-config-keys.txt (custom-lib-path, parse-bbox-func-name)
 * BEFORE the engine caller existed — not mirrored from nvinfer_engine.c.
 *
 * Dummy/passthrough nvinfer (no ONNX, no yolo11n) + fixture parser .so must
 * attach exactly the bbox the parser returned. Missing lib/symbol must not
 * crash. Without those keys, dummy still attaches nothing (YOLO path idle).
 */
#include <gst/gst.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "gstnvinfer.h"
#include "nvdsmeta.h"
#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"
#include "nvinfer_test_parse_expect.h"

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

static int near_f(float a, float b)
{
    return fabsf(a - b) < 1e-4f;
}

static void write_ini(const char *path, const char *lib, const char *func, int cluster_mode)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write ini");
    if (!f)
        return;
    fprintf(f,
            "[property]\n"
            "gpu-id=0\n"
            "batch-size=1\n"
            "network-type=0\n"
            "num-detected-classes=80\n"
            "gie-unique-id=1\n"
            /* network == 160x120 test frame: parser boxes are network pixels (#326) */
            "infer-dims=3;120;160\n"
            "cluster-mode=%d\n"
            "custom-lib-path=%s\n"
            "parse-bbox-func-name=%s\n"
            "parse-bbox-instance-mask-func-name=NvDsInferParseCustomMaskNoop\n"
            "\n"
            "[class-attrs-all]\n"
            "pre-cluster-threshold=0.25\n"
            "topk=20\n",
            cluster_mode, lib ? lib : "", func ? func : "");
    fclose(f);
}

static void test_cfg_stores_keys(void)
{
    char dir[] = "/tmp/nvinfer-cparse-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp cfg");
    char path[256];
    snprintf(path, sizeof path, "%s/pgie.txt", dir);
    write_ini(path, "libfoo.so", "NvDsInferParseCustomBar", 4);

    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    CHECK(cfg.custom_lib_path[0] == 0, "custom-lib-path default empty");
    CHECK(cfg.parse_bbox_func_name[0] == 0, "parse-bbox-func-name default empty");
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, NULL), "parse ini");

    char expect_lib[512];
    snprintf(expect_lib, sizeof expect_lib, "%s/libfoo.so", dir);
    CHECK(strcmp(cfg.custom_lib_path, expect_lib) == 0, "relative custom-lib-path vs INI dir");
    CHECK(strcmp(cfg.parse_bbox_func_name, "NvDsInferParseCustomBar") == 0,
          "parse-bbox-func-name stored");
    CHECK(strcmp(cfg.parse_bbox_instance_mask_func_name, "NvDsInferParseCustomMaskNoop") == 0,
          "parse-bbox-instance-mask-func-name stored");
    nvinfer_cfg_clear(&cfg);

    write_ini(path, "/abs/libbar.so", NVINFER_TEST_PARSE_FUNC_NAME, 2);
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, NULL), "parse abs");
    CHECK(strcmp(cfg.custom_lib_path, "/abs/libbar.so") == 0, "absolute custom-lib-path kept");
    nvinfer_cfg_clear(&cfg);
}

static void test_cfg_without_keys_empty(void)
{
    char dir[] = "/tmp/nvinfer-cparse0-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp none");
    char path[256];
    snprintf(path, sizeof path, "%s/pgie.txt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write bare ini");
    if (!f)
        return;
    fputs("[property]\ngpu-id=0\nbatch-size=1\nnetwork-type=0\n", f);
    fclose(f);

    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, NULL), "parse bare");
    CHECK(cfg.custom_lib_path[0] == 0, "no custom-lib-path");
    CHECK(cfg.parse_bbox_func_name[0] == 0, "no parse-bbox-func-name");
    nvinfer_cfg_clear(&cfg);
}

static int obj_matches_expect(const NvDsObjectMeta *obj)
{
    if (!obj)
        return 0;
    return (guint)obj->class_id == NVINFER_TEST_PARSE_CLASS_ID &&
           near_f(obj->rect_params.left, NVINFER_TEST_PARSE_LEFT) &&
           near_f(obj->rect_params.top, NVINFER_TEST_PARSE_TOP) &&
           near_f(obj->rect_params.width, NVINFER_TEST_PARSE_WIDTH) &&
           near_f(obj->rect_params.height, NVINFER_TEST_PARSE_HEIGHT);
}

static void test_engine_dummy_attaches_parser_bbox(void)
{
    const char *lib = NVINFER_TEST_PARSE_LIB;
    CHECK(lib && lib[0], "fixture .so path");
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.custom_lib_path, lib, sizeof cfg.custom_lib_path);
    g_strlcpy(cfg.parse_bbox_func_name, NVINFER_TEST_PARSE_FUNC_NAME,
              sizeof cfg.parse_bbox_func_name);
    cfg.network_type = 0;
    cfg.num_classes = 80;
    cfg.cluster_mode = 4;
    cfg.unique_id = 1;
    cfg.topk = 20;
    cfg.has_bg_color = TRUE;
    cfg.bg_rgba[1] = 1.f;
    cfg.bg_rgba[3] = 0.5f;
    cfg.class_attrs[NVINFER_TEST_PARSE_CLASS_ID].mask = NVINFER_CLASS_BORDER;
    cfg.class_attrs[NVINFER_TEST_PARSE_CLASS_ID].border_rgba[0] = 1.f;
    cfg.class_attrs[NVINFER_TEST_PARSE_CLASS_ID].border_rgba[3] = 1.f;

    NvInferEngine *eng = nvinfer_engine_open(&cfg);
    CHECK(eng != NULL, "engine_open dummy + custom parser (no onnx)");
    if (!eng)
        return;
    CHECK(nvinfer_engine_ready(eng), "dummy custom parser is ready");
    CHECK(nvinfer_engine_backend(eng) && strcmp(nvinfer_engine_backend(eng), "dummy") == 0,
          "backend dummy");

    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    CHECK(batch != NULL, "batch meta");
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    fm->source_frame_width = 160;
    fm->source_frame_height = 120;
    nvds_add_frame_meta_to_batch(batch, fm);

    CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch) == TRUE, "infer_frame dummy custom");
    guint nobj = 0;
    NvDsObjectMeta *got = NULL;
    for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next) {
        nobj++;
        got = (NvDsObjectMeta *)l->data;
    }
    CHECK(nobj == 1, "exactly one object from custom parser");
    CHECK(obj_matches_expect(got), "attached class/left/top/width/height match parser");
    if (got) {
        CHECK(got->unique_component_id == 1, "unique_component_id from gie-unique-id");
        CHECK(near_f(got->confidence, NVINFER_TEST_PARSE_CONF), "confidence from parser");
        CHECK(near_f(got->rect_params.border_color.red, 1.f), "per-class border applied");
        CHECK(got->rect_params.has_bg_color && near_f(got->rect_params.bg_color.green, 1.f),
              "all-class background applied");
    }

    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);

    cfg.filter_out_class_ids[0] = NVINFER_TEST_PARSE_CLASS_ID;
    cfg.n_filter_out_class_ids = 1;
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng != NULL, "filtered custom parser opens");
    if (eng) {
        batch = nvds_create_batch_meta(1);
        fm = nvds_acquire_frame_meta_from_pool(batch);
        fm->source_frame_width = 160;
        fm->source_frame_height = 120;
        nvds_add_frame_meta_to_batch(batch, fm);
        CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch), "filtered parser runs");
        CHECK(fm->obj_meta_list == NULL, "filtered class creates no object metadata");
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(eng);
    }
}

static void test_engine_missing_lib_or_symbol(void)
{
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.custom_lib_path, "/no/such/libnvinfer_parse_missing.so",
              sizeof cfg.custom_lib_path);
    g_strlcpy(cfg.parse_bbox_func_name, NVINFER_TEST_PARSE_FUNC_NAME,
              sizeof cfg.parse_bbox_func_name);
    CHECK(nvinfer_engine_open(&cfg) == NULL, "missing lib → no engine (skip, no crash)");

    nvinfer_cfg_init(&cfg);
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PARSE_LIB, sizeof cfg.custom_lib_path);
    g_strlcpy(cfg.parse_bbox_func_name, "NoSuchNvDsInferParseCustom",
              sizeof cfg.parse_bbox_func_name);
    CHECK(nvinfer_engine_open(&cfg) == NULL, "missing symbol → no engine (skip, no crash)");

    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_engine_open(&cfg) == NULL, "no onnx and no parser → dummy NULL");
}

static void test_custom_classifier_parser(void)
{
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    cfg.network_type = 1;
    cfg.process_mode = 2;
    cfg.unique_id = 9;
    cfg.num_classes = 4;
    g_strlcpy(cfg.classifier_type, "vehicle", sizeof cfg.classifier_type);
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PARSE_LIB, sizeof cfg.custom_lib_path);
    g_strlcpy(cfg.parse_classifier_func_name, "NvDsInferClassiferParseCustomTest",
              sizeof cfg.parse_classifier_func_name);
    NvInferEngine *eng = nvinfer_engine_open(&cfg);
    CHECK(eng && nvinfer_engine_ready(eng), "classifier parser opens without model");
    if (eng) {
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        nvds_add_frame_meta_to_batch(batch, frame);
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        nvds_add_obj_meta_to_frame(frame, obj, NULL);
        CHECK(nvinfer_engine_infer_object(eng, NULL, frame, batch, obj),
              "custom classifier parser runs on dummy backend");
        NvDsClassifierMeta *cm = obj->classifier_meta_list
                                     ? (NvDsClassifierMeta *)obj->classifier_meta_list->data
                                     : NULL;
        CHECK(cm && cm->unique_component_id == 9 && cm->classifier_type &&
                  strcmp(cm->classifier_type, "vehicle") == 0,
              "classifier metadata carries configured id and type");
        NvDsLabelInfo *li = cm && cm->label_info_list
                                ? (NvDsLabelInfo *)cm->label_info_list->data
                                : NULL;
        CHECK(li && li->result_class_id == 3 && near_f(li->result_prob, 0.9f) &&
                  strcmp(li->result_label, "sedan") == 0,
              "custom parser attribute reaches classifier label metadata");
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(eng);
    }
    nvinfer_cfg_clear(&cfg);
}

typedef struct {
    guint frames;
    guint objs;
    gint class_id;
    gfloat left, top, width, height;
} Probe;

static GstPadProbeReturn count_objs(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    Probe *p = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch;
    NvDsFrameMeta *fm;
    if (!buf)
        return GST_PAD_PROBE_OK;
    batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    p->frames++;
    fm = nvds_get_nth_frame_meta(batch->frame_meta_list, 0);
    if (!fm)
        return GST_PAD_PROBE_OK;
    for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *obj = (NvDsObjectMeta *)l->data;
        if (!obj)
            continue;
        p->objs++;
        p->class_id = obj->class_id;
        p->left = obj->rect_params.left;
        p->top = obj->rect_params.top;
        p->width = obj->rect_params.width;
        p->height = obj->rect_params.height;
    }
    return GST_PAD_PROBE_OK;
}

static void wait_eos(GstElement *pipe, const char *tag)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, tag);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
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

static void test_gst_dummy_custom_lib(void)
{
    const char *lib = NVINFER_TEST_PARSE_LIB;
    char dir[] = "/tmp/nvinfer-cparse-gst-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp gst");
    char path[256];
    snprintf(path, sizeof path, "%s/pgie.txt", dir);
    write_ini(path, lib, NVINFER_TEST_PARSE_FUNC_NAME, 4);

    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=3 pattern=ball ! "
             "video/x-raw,format=NV12,width=160,height=120,framerate=30/1 ! "
             "nvinfer name=pgie config-file-path=%s ! fakesink name=sink sync=false",
             path);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "parse dummy+custom pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    GstPad *pad = gst_element_get_static_pad(sink, "sink");
    Probe p;
    memset(&p, 0, sizeof p);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_objs, &p, NULL);
    wait_eos(pipe, "dummy custom parser EOS");
    CHECK(p.frames >= 1, "probed frames");
    CHECK(p.objs == p.frames, "one object per frame from custom parser");
    CHECK((guint)p.class_id == NVINFER_TEST_PARSE_CLASS_ID, "gst class_id");
    CHECK(near_f(p.left, NVINFER_TEST_PARSE_LEFT), "gst left");
    CHECK(near_f(p.top, NVINFER_TEST_PARSE_TOP), "gst top");
    CHECK(near_f(p.width, NVINFER_TEST_PARSE_WIDTH), "gst width");
    CHECK(near_f(p.height, NVINFER_TEST_PARSE_HEIGHT), "gst height");
    gst_object_unref(pad);
    gst_object_unref(sink);
    gst_object_unref(pipe);
}

static void test_gst_relative_custom_lib_path(void)
{
    const char *lib = NVINFER_TEST_PARSE_LIB;
    char *libdir = g_path_get_dirname(lib);
    char *base = g_path_get_basename(lib);
    char path[512];
    snprintf(path, sizeof path, "%s/pgie.txt", libdir);
    write_ini(path, base, NVINFER_TEST_PARSE_FUNC_NAME, 2);

    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, NULL), "parse relative next to .so");
    CHECK(strcmp(cfg.custom_lib_path, lib) == 0, "resolved custom-lib-path equals fixture .so");

    NvInferEngine *eng = nvinfer_engine_open(&cfg);
    CHECK(eng != NULL, "engine_open via relative custom-lib-path");
    if (eng) {
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
        nvds_add_frame_meta_to_batch(batch, fm);
        CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch) == TRUE, "infer relative");
        guint nobj = 0;
        NvDsObjectMeta *got = NULL;
        for (NvDsMetaList *l = fm->obj_meta_list; l; l = l->next) {
            nobj++;
            got = (NvDsObjectMeta *)l->data;
        }
        CHECK(nobj == 1, "relative path attached one object");
        CHECK(obj_matches_expect(got), "NMS cluster-mode=2 keeps the single parser bbox");
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(eng);
    }
    nvinfer_cfg_clear(&cfg);
    g_free(libdir);
    g_free(base);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvinfer_register(NULL), "register");
    CHECK(NVINFER_TEST_PARSE_LIB[0] != 0, "NVINFER_TEST_PARSE_LIB");
    test_cfg_stores_keys();
    test_cfg_without_keys_empty();
    test_engine_missing_lib_or_symbol();
    test_custom_classifier_parser();
    test_engine_dummy_attaches_parser_bbox();
    test_gst_dummy_custom_lib();
    test_gst_relative_custom_lib_path();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinfer_custom_parser: all checks passed\n");
    return 0;
}
