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
#include <dlfcn.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "gst-nvevent.h"
#include "gstnvinfer.h"
#include "nvdsmeta.h"
#include "nvbufsurface.h"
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
    cfg.clip_object_outside_roi = TRUE;
    cfg.infer_w = 80;
    cfg.infer_h = 60;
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

    float borrowed_tensor[3 * 8 * 8] = {0};
    nvinfer_engine_bind_tensor(eng, borrowed_tensor, 0, 3, 8, 8, 20, 10, 80, 60);
    CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch),
          "dummy parser consumes preprocessed ROI coordinates");
    nvinfer_engine_bind_tensor(eng, NULL, 0, 0, 0, 0, 0, 0, 0, 0);
    got = (NvDsObjectMeta *)g_list_last(fm->obj_meta_list)->data;
    CHECK(got && near_f(got->rect_params.left, NVINFER_TEST_PARSE_LEFT + 20.f) &&
              near_f(got->rect_params.top, NVINFER_TEST_PARSE_TOP + 10.f),
          "preprocessed ROI detections map into frame coordinates");
    nvinfer_engine_bind_tensor(eng, borrowed_tensor, 0, 3, 8, 8, 20, 10, 80, 60);
    nvinfer_engine_bind_tensor_transform(eng, 2.f, 2.f, 10.f, 5.f);
    CHECK(nvinfer_engine_infer_frame(eng, NULL, fm, batch),
          "dummy parser consumes letterboxed preprocessed ROI");
    nvinfer_engine_bind_tensor(eng, NULL, 0, 0, 0, 0, 0, 0, 0, 0);
    got = (NvDsObjectMeta *)g_list_last(fm->obj_meta_list)->data;
    CHECK(got && near_f(got->rect_params.left, 20.f) && near_f(got->rect_params.top, 17.5f) &&
              near_f(got->rect_params.width, 15.f) && near_f(got->rect_params.height, 20.f),
          "producer scale and padding invert before ROI origin translation");
    NvDsObjectMeta *parent = nvds_acquire_obj_meta_from_pool(batch);
    parent->rect_params.left = 20.5f;
    parent->rect_params.top = 10.5f;
    parent->rect_params.width = 120.4f;
    parent->rect_params.height = 90.4f;
    nvds_add_obj_meta_to_frame(fm, parent, NULL);
    nvinfer_engine_bind_tensor(eng, borrowed_tensor, 0, 3, 8, 8, 20, 10, 80, 30);
    CHECK(nvinfer_engine_infer_object(eng, NULL, fm, batch, parent),
          "secondary parser consumes normalized producer ROI");
    nvinfer_engine_bind_tensor(eng, NULL, 0, 0, 0, 0, 0, 0, 0, 0);
    got = (NvDsObjectMeta *)g_list_last(fm->obj_meta_list)->data;
    CHECK(got && got->parent == parent && near_f(got->rect_params.left, 30.f) &&
              near_f(got->rect_params.top, 30.f) && near_f(got->rect_params.height, 10.f),
          "secondary crop uses producer integer rectangle, not fractional object box");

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
        NvDsLabelInfo *li =
            cm && cm->label_info_list ? (NvDsLabelInfo *)cm->label_info_list->data : NULL;
        CHECK(li && li->result_class_id == 3 && near_f(li->result_prob, 0.9f) &&
                  strcmp(li->result_label, "sedan") == 0,
              "custom parser attribute reaches classifier label metadata");
        CHECK(obj->text_params.display_text && strcmp(obj->text_params.display_text, "sedan") == 0,
              "secondary classifier result reaches object display text");
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(eng);
    }
    nvinfer_cfg_clear(&cfg);
}

/* Secondary detector boxes are relative to the parent object's crop. The
 * fixture returns network-space (10,20,30,40) for a 160x120 tensor. */
static void test_secondary_detector_parent_and_roi(void)
{
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    cfg.network_type = 0;
    cfg.process_mode = 2;
    cfg.unique_id = 9;
    cfg.num_classes = 80;
    cfg.cluster_mode = 4;
    cfg.infer_w = 160;
    cfg.infer_h = 120;
    cfg.roi_top_offset = 25;
    cfg.roi_bottom_offset = 10;
    cfg.crop_objects_to_roi_boundary = TRUE;
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PARSE_LIB, sizeof cfg.custom_lib_path);
    g_strlcpy(cfg.parse_bbox_func_name, NVINFER_TEST_PARSE_FUNC_NAME,
              sizeof cfg.parse_bbox_func_name);
    NvInferEngine *eng = nvinfer_engine_open(&cfg);
    CHECK(eng && nvinfer_engine_ready(eng), "secondary detector parser ready");
    if (!eng)
        return;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_frame_width = 160;
    frame->source_frame_height = 120;
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *parent = nvds_acquire_obj_meta_from_pool(batch);
    parent->unique_component_id = 1;
    parent->class_id = 0;
    parent->rect_params.left = 40;
    parent->rect_params.top = 20;
    parent->rect_params.width = 80;
    parent->rect_params.height = 60;
    nvds_add_obj_meta_to_frame(frame, parent, NULL);
    CHECK(nvinfer_engine_infer_objects(eng, NULL, frame, batch),
          "secondary detector parses only entry objects without recursing into children");
    NvDsObjectMeta *child = NULL;
    guint children = 0;
    for (NvDsMetaList *l = frame->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *obj = l->data;
        if (obj && obj != parent) {
            child = obj;
            children++;
        }
    }
    CHECK(children == 1 && child && child->parent == parent,
          "one detection linked to source object");
    if (child) {
        CHECK(child->unique_component_id == 9 && child->class_id == NVINFER_TEST_PARSE_CLASS_ID,
              "secondary detection keeps parser class and GIE id");
        CHECK(near_f(child->rect_params.left, 45.f) && near_f(child->rect_params.top, 30.f) &&
                  near_f(child->rect_params.width, 15.f) && near_f(child->rect_params.height, 20.f),
              "network box maps through parent crop to frame");
        CHECK(parent->classifier_meta_list == NULL, "detector output is not classifier metadata");
    }
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);

    cfg.roi_bottom_offset = 25; /* ROI ends at y=95 */
    eng = nvinfer_engine_open(&cfg);
    CHECK(eng != NULL, "clipped secondary detector parser ready");
    if (!eng)
        return;
    batch = nvds_create_batch_meta(1);
    frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_frame_width = 160;
    frame->source_frame_height = 120;
    nvds_add_frame_meta_to_batch(batch, frame);
    parent = nvds_acquire_obj_meta_from_pool(batch);
    parent->unique_component_id = 1;
    parent->class_id = 0;
    parent->rect_params.left = 40;
    parent->rect_params.top = 80;
    parent->rect_params.width = 80;
    parent->rect_params.height = 40;
    nvds_add_obj_meta_to_frame(frame, parent, NULL);
    CHECK(nvinfer_engine_infer_object(eng, NULL, frame, batch, parent),
          "clipped secondary detector runs");
    child = NULL;
    for (NvDsMetaList *l = frame->obj_meta_list; l; l = l->next)
        if (l->data != parent)
            child = l->data;
    CHECK(child && child->parent == parent, "clipped detection retains parent");
    if (child)
        CHECK(near_f(child->rect_params.top, 86.6667f) &&
                  near_f(child->rect_params.height, 8.3333f),
              "detector box clipped to bottom ROI boundary");
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
}

static gboolean secondary_box_with_roi(const NvInferCfg *cfg, float *top, float *height)
{
    NvInferEngine *eng = nvinfer_engine_open(cfg);
    CHECK(eng != NULL, "ROI detector fixture opens");
    if (!eng)
        return FALSE;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_frame_width = 160;
    frame->source_frame_height = 120;
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *parent = nvds_acquire_obj_meta_from_pool(batch);
    parent->unique_component_id = 1;
    parent->rect_params.left = 40;
    parent->rect_params.top = 20;
    parent->rect_params.width = 80;
    parent->rect_params.height = 60;
    nvds_add_obj_meta_to_frame(frame, parent, NULL);
    CHECK(nvinfer_engine_infer_object(eng, NULL, frame, batch, parent), "ROI detector runs");
    gboolean found = FALSE;
    for (NvDsMetaList *l = frame->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *obj = l->data;
        if (obj && obj != parent) {
            found = TRUE;
            if (top)
                *top = obj->rect_params.top;
            if (height)
                *height = obj->rect_params.height;
        }
    }
    nvds_destroy_batch_meta(batch);
    nvinfer_engine_close(eng);
    return found;
}

/* The open metadata contract discards any box crossing explicit ROI bounds
 * unless crop-objects-to-roi-boundary is enabled, with per-class overrides. */
static void test_secondary_detector_roi_filter_contract(void)
{
    void *lib = dlopen(NVINFER_TEST_PARSE_LIB, RTLD_NOW | RTLD_LOCAL);
    CHECK(lib != NULL, "open class-varying detector fixture");
    if (!lib)
        return;
    void (*set_class)(int) = dlsym(lib, "NvDsInferTestDetectionClass");
    CHECK(set_class != NULL, "detector class fixture control available");
    if (!set_class) {
        dlclose(lib);
        return;
    }
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    cfg.network_type = 0;
    cfg.process_mode = 2;
    cfg.num_classes = 80;
    cfg.cluster_mode = 4;
    cfg.infer_w = 160;
    cfg.infer_h = 120;
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PARSE_LIB, sizeof cfg.custom_lib_path);
    g_strlcpy(cfg.parse_bbox_func_name, NVINFER_TEST_PARSE_FUNC_NAME,
              sizeof cfg.parse_bbox_func_name);
    set_class(7);
    cfg.roi_top_offset = 35; /* box y=30..50 crosses top */
    CHECK(!secondary_box_with_roi(&cfg, NULL, NULL), "noncropping ROI rejects top overlap");
    cfg.roi_top_offset = 0;
    cfg.roi_bottom_offset = 75; /* ROI ends at y=45 */
    CHECK(!secondary_box_with_roi(&cfg, NULL, NULL), "noncropping ROI rejects bottom overlap");
    cfg.roi_bottom_offset = 0;
    cfg.class_attrs[7].mask = NVINFER_CLASS_ROI_TOP;
    cfg.class_attrs[7].roi_top_offset = 25;
    cfg.class_attrs[8].mask = NVINFER_CLASS_ROI_TOP;
    cfg.class_attrs[8].roi_top_offset = 40;
    CHECK(secondary_box_with_roi(&cfg, NULL, NULL), "class 7 box fits its ROI");
    set_class(8);
    CHECK(!secondary_box_with_roi(&cfg, NULL, NULL), "class 8 box crosses its ROI");
    cfg.crop_objects_to_roi_boundary = TRUE;
    float top = 0, height = 0;
    CHECK(secondary_box_with_roi(&cfg, &top, &height) && near_f(top, 40.f) && near_f(height, 10.f),
          "class 8 overlap clips to its ROI when cropping is enabled");
    set_class(NVINFER_TEST_PARSE_CLASS_ID);
    nvinfer_cfg_clear(&cfg);
    dlclose(lib);
}

static void test_zero_bottom_offset_frame_boundary(void)
{
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    cfg.network_type = 0;
    cfg.process_mode = 2;
    cfg.operate_on_gie_id = 1;
    cfg.num_classes = 80;
    cfg.cluster_mode = 4;
    cfg.infer_w = 160;
    cfg.infer_h = 40;
    g_strlcpy(cfg.custom_lib_path, NVINFER_TEST_PARSE_LIB, sizeof cfg.custom_lib_path);
    g_strlcpy(cfg.parse_bbox_func_name, NVINFER_TEST_PARSE_FUNC_NAME,
              sizeof cfg.parse_bbox_func_name);
    for (guint crop = 0; crop < 2; crop++) {
        cfg.crop_objects_to_roi_boundary = crop;
        NvInferEngine *eng = nvinfer_engine_open(&cfg);
        CHECK(eng != NULL, "zero-bottom-offset detector opens");
        if (!eng)
            break;
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->source_frame_width = 160;
        frame->source_frame_height = 120;
        nvds_add_frame_meta_to_batch(batch, frame);
        NvDsObjectMeta *parent = nvds_acquire_obj_meta_from_pool(batch);
        parent->unique_component_id = 1;
        parent->rect_params.left = 20;
        parent->rect_params.top = 90;
        parent->rect_params.width = 80;
        parent->rect_params.height = 30; /* fixture box maps to y=105..135 */
        nvds_add_obj_meta_to_frame(frame, parent, NULL);
        CHECK(nvinfer_engine_infer_object(eng, NULL, frame, batch, parent),
              "zero-bottom-offset detector runs");
        NvDsObjectMeta *obj = NULL;
        for (NvDsMetaList *l = frame->obj_meta_list; l; l = l->next)
            if (l->data != parent)
                obj = l->data;
        if (crop)
            CHECK(obj && near_f(obj->rect_params.top, 105.f) &&
                      near_f(obj->rect_params.height, 15.f),
                  "cropping clips at frame bottom with zero bottom offset");
        else
            CHECK(!obj, "noncropping rejects frame-bottom overlap at zero offset");
        nvds_destroy_batch_meta(batch);
        nvinfer_engine_close(eng);
    }
    nvinfer_cfg_clear(&cfg);
}

typedef struct ReinferProbe {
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

static gboolean wait_for_eos(GstElement *pipe, const char *tag)
{
    gboolean got_eos = FALSE;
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
            got_eos = GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
        }
        gst_message_unref(msg);
    }
    gst_object_unref(bus);
    return got_eos;
}

static void wait_eos(GstElement *pipe, const char *tag)
{
    wait_for_eos(pipe, tag);
    gst_element_set_state(pipe, GST_STATE_NULL);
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

typedef struct {
    guint frames;
    guint injected;
    guint classified;
    guint labels[8];
    guint label_ids[8];
    guint second_label_ids[8];
    gboolean changing_ids;
    gboolean grow_on_fourth;
    gboolean track_retention;
    gboolean deterministic_reuse;
    guint reset_event_type;
    gint frame_numbers[8];
    guint retained_at_output;
    GstBuffer *held_buffers[20];
    gint live_surface_leases;
    gint released_surface_leases;
    int (*gate_wait_entered)(int, int);
    int (*gate_wait_completed)(int, int);
    void (*gate_release_through)(int);
    gint64 first_sink_us;
    gint64 first_latency_us;
} ReinferProbe;

typedef struct {
    NvBufSurface *surface;
    ReinferProbe *probe;
    gint refs;
} TrackedSurfaceLease;

/* Same public GstMeta prefix consumed by the mux-surface peek helper. */
typedef struct {
    GstMeta meta;
    NvBufSurface *surface;
    gboolean owns_ref;
    TrackedSurfaceLease *lease;
} TrackedSurfaceMeta;

static gboolean tracked_surface_meta_init(GstMeta *meta, gpointer params, GstBuffer *buffer)
{
    (void)params;
    (void)buffer;
    TrackedSurfaceMeta *m = (TrackedSurfaceMeta *)meta;
    m->surface = NULL;
    m->owns_ref = FALSE;
    m->lease = NULL;
    return TRUE;
}

static void tracked_surface_meta_free(GstMeta *meta, GstBuffer *buffer)
{
    (void)buffer;
    TrackedSurfaceLease *lease = ((TrackedSurfaceMeta *)meta)->lease;
    if (lease && g_atomic_int_dec_and_test(&lease->refs)) {
        CHECK(NvBufSurfaceDestroy(lease->surface) == 0, "release tracked surface lease");
        g_atomic_int_add(&lease->probe->live_surface_leases, -1);
        g_atomic_int_inc(&lease->probe->released_surface_leases);
        g_free(lease);
    }
}

static const GstMetaInfo *tracked_surface_meta_info(void);

static gboolean tracked_surface_meta_transform(GstBuffer *dest, GstMeta *meta, GstBuffer *src,
                                               GQuark type, gpointer data)
{
    (void)src;
    (void)data;
    if (!GST_META_TRANSFORM_IS_COPY(type))
        return TRUE;
    TrackedSurfaceMeta *m = (TrackedSurfaceMeta *)meta;
    g_atomic_int_inc(&m->lease->refs);
    TrackedSurfaceMeta *copy =
        (TrackedSurfaceMeta *)gst_buffer_add_meta(dest, tracked_surface_meta_info(), NULL);
    if (!copy) {
        g_atomic_int_add(&m->lease->refs, -1);
        return FALSE;
    }
    copy->surface = m->surface;
    copy->owns_ref = TRUE;
    copy->lease = m->lease;
    return TRUE;
}

static const GstMetaInfo *tracked_surface_meta_info(void)
{
    static const GstMetaInfo *info;
    static gsize once;
    if (g_once_init_enter(&once)) {
        GType api = g_type_from_name("GstNvMuxSurfaceMetaAPI");
        if (!api) {
            static const gchar *tags[] = {NULL};
            api = gst_meta_api_type_register("GstNvMuxSurfaceMetaAPI", tags);
        }
        info = gst_meta_register(api, "TrackedNvMuxSurfaceMeta", sizeof(TrackedSurfaceMeta),
                                 tracked_surface_meta_init, tracked_surface_meta_free,
                                 tracked_surface_meta_transform);
        g_once_init_leave(&once, 1);
    }
    return info;
}

static void attach_tracked_surface(GstBuffer *buffer, ReinferProbe *probe)
{
    NvBufSurfaceCreateParams params = {0};
    params.width = 16;
    params.height = 16;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *surface = NULL;
    CHECK(NvBufSurfaceCreate(&surface, 1, &params) == 0, "allocate tracked surface lease");
    if (!surface)
        return;
    TrackedSurfaceMeta *meta =
        (TrackedSurfaceMeta *)gst_buffer_add_meta(buffer, tracked_surface_meta_info(), NULL);
    CHECK(meta != NULL, "attach tracked surface lease");
    if (!meta) {
        NvBufSurfaceDestroy(surface);
        return;
    }
    TrackedSurfaceLease *lease = g_new0(TrackedSurfaceLease, 1);
    lease->surface = surface;
    lease->probe = probe;
    lease->refs = 1;
    meta->surface = surface;
    meta->owns_ref = TRUE;
    meta->lease = lease;
    g_atomic_int_inc(&probe->live_surface_leases);
}

static gboolean wait_for_task_buffer_release(GstBuffer *buffer)
{
    gint64 deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    while (GST_MINI_OBJECT_REFCOUNT_VALUE(buffer) != 1) {
        if (g_get_monotonic_time() >= deadline)
            return FALSE;
        g_thread_yield();
    }
    return TRUE;
}

static void release_tracked_buffers(ReinferProbe *probe)
{
    for (guint i = 0; i < G_N_ELEMENTS(probe->held_buffers); i++) {
        GstBuffer *buffer = probe->held_buffers[i];
        if (!buffer)
            continue;
        CHECK(GST_MINI_OBJECT_REFCOUNT_VALUE(buffer) == 1,
              "async backlog/cancellation releases its GstBuffer reference");
        gst_buffer_unref(buffer);
        probe->held_buffers[i] = NULL;
    }
    CHECK(g_atomic_int_get(&probe->live_surface_leases) == 0 &&
              g_atomic_int_get(&probe->released_surface_leases) == (gint)probe->injected,
          "async backlog/cancellation releases every surface lease");
}

static GstPadProbeReturn inject_tracked_object(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    ReinferProbe *probe = user;
    if (probe && !probe->first_sink_us)
        probe->first_sink_us = g_get_monotonic_time();
    if (probe && probe->injected == 1 && probe->reset_event_type) {
        if (probe->deterministic_reuse)
            CHECK(probe->gate_wait_entered(1, 5000), "old classifier entered before source reset");
        GstEvent *event = gst_event_new_custom(
            (GstEventType)probe->reset_event_type,
            gst_structure_new("source-reuse", "source-id", G_TYPE_UINT, 0u, NULL));
        CHECK(gst_pad_push_event(pad, event), "source removal event reaches nvinfer");
    }
    if (probe && probe->deterministic_reuse && probe->injected == 2) {
        probe->gate_release_through(1);
        CHECK(probe->gate_wait_completed(1, 5000),
              "old-generation classifier completes after source reset");
        CHECK(wait_for_task_buffer_release(probe->held_buffers[0]),
              "old-generation result queued and its input reference released");
        CHECK(probe->gate_wait_entered(2, 5000),
              "replacement classifier is blocked before stale-result collection");
    }
    if (probe && probe->deterministic_reuse && probe->injected == 3)
        CHECK(wait_for_task_buffer_release(probe->held_buffers[1]),
              "replacement result queued before next source buffer");
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    buf = gst_buffer_make_writable(buf);
    GST_PAD_PROBE_INFO_DATA(info) = buf;
    if (probe && (probe->track_retention || probe->deterministic_reuse)) {
        CHECK(probe->injected < G_N_ELEMENTS(probe->held_buffers), "tracked buffer slot exists");
        if (probe->injected < G_N_ELEMENTS(probe->held_buffers))
            attach_tracked_surface(buf, probe);
    }
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->frame_num = probe && probe->injected < G_N_ELEMENTS(probe->frame_numbers) &&
                               probe->frame_numbers[probe->injected]
                           ? probe->frame_numbers[probe->injected]
                           : (gint)(probe ? probe->injected + 1 : 1);
    frame->source_frame_width = 160;
    frame->source_frame_height = 120;
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->unique_component_id = 1;
    obj->class_id = 0;
    obj->object_id = 123 + (probe && probe->changing_ids ? probe->injected : 0);
    obj->rect_params.left = 20;
    obj->rect_params.top = 20;
    obj->rect_params.width = probe && probe->grow_on_fourth && probe->injected == 3 ? 100 : 80;
    obj->rect_params.height = 60;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    CHECK(meta != NULL, "attach batch to tracked buffer");
    if (meta)
        meta->meta_type = NVDS_BATCH_GST_META;
    if (probe)
        probe->injected++;
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn count_tracked_labels(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    ReinferProbe *p = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    /* The forwarding path owns one ref; an extra ref is retained by async work. */
    if (p->track_retention && buf && GST_MINI_OBJECT_REFCOUNT_VALUE(buf) > 1)
        p->retained_at_output++;
    if ((p->track_retention || p->deterministic_reuse) && buf &&
        p->frames < G_N_ELEMENTS(p->held_buffers))
        p->held_buffers[p->frames] = gst_buffer_ref(buf);
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    if (!batch)
        return GST_PAD_PROBE_OK;
    NvDsFrameMeta *frame = nvds_get_nth_frame_meta(batch->frame_meta_list, 0);
    if (!frame || !frame->obj_meta_list)
        return GST_PAD_PROBE_OK;
    NvDsObjectMeta *obj = frame->obj_meta_list->data;
    if (p->frames == 0 && p->first_sink_us)
        p->first_latency_us = g_get_monotonic_time() - p->first_sink_us;
    if (p->frames < G_N_ELEMENTS(p->labels))
        p->labels[p->frames] = obj && obj->classifier_meta_list ? 1u : 0u;
    if (p->frames < G_N_ELEMENTS(p->label_ids) && obj && obj->classifier_meta_list) {
        NvDsClassifierMeta *cm = obj->classifier_meta_list->data;
        NvDsLabelInfo *li = cm && cm->label_info_list ? cm->label_info_list->data : NULL;
        p->label_ids[p->frames] = li ? (guint)li->result_class_id : 0;
    }
    NvDsFrameMeta *second_frame = nvds_get_nth_frame_meta(batch->frame_meta_list, 1);
    if (p->frames < G_N_ELEMENTS(p->second_label_ids) && second_frame &&
        second_frame->obj_meta_list) {
        NvDsObjectMeta *second = second_frame->obj_meta_list->data;
        NvDsClassifierMeta *cm =
            second && second->classifier_meta_list ? second->classifier_meta_list->data : NULL;
        NvDsLabelInfo *li = cm && cm->label_info_list ? cm->label_info_list->data : NULL;
        p->second_label_ids[p->frames] = li ? (guint)li->result_class_id : 0;
    }
    p->frames++;
    if (obj && obj->classifier_meta_list)
        p->classified++;
    if (p->deterministic_reuse && p->frames == 3) {
        p->gate_release_through(2);
        CHECK(p->gate_wait_completed(2, 5000),
              "replacement classifier completes after stale check");
    }
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn inject_two_sources(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    ReinferProbe *p = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    buf = gst_buffer_make_writable(buf);
    GST_PAD_PROBE_INFO_DATA(info) = buf;
    NvDsBatchMeta *batch = nvds_create_batch_meta(2);
    for (guint source = 0; source < 2; source++) {
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        frame->source_id = source;
        frame->frame_num = source == 0 ? (p->injected == 0   ? 1
                                          : p->injected == 1 ? 4
                                                             : 5)
                                       : (gint)p->injected + 1;
        frame->source_frame_width = 160;
        frame->source_frame_height = 120;
        nvds_add_frame_meta_to_batch(batch, frame);
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        obj->unique_component_id = 1;
        obj->class_id = 0;
        obj->object_id = 123;
        obj->rect_params.left = 20;
        obj->rect_params.top = 20;
        obj->rect_params.width = 80;
        obj->rect_params.height = 60;
        nvds_add_obj_meta_to_frame(frame, obj, NULL);
    }
    NvDsMeta *meta = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                              nvds_batch_meta_release_func);
    CHECK(meta != NULL, "attach two-source batch");
    if (meta)
        meta->meta_type = NVDS_BATCH_GST_META;
    p->injected++;
    return GST_PAD_PROBE_OK;
}

static gpointer stop_tracked_pipeline(gpointer user)
{
    gst_element_set_state(GST_ELEMENT(user), GST_STATE_NULL);
    return NULL;
}

static void run_tracked_case(const char *extra_cfg, guint buffers, guint sleep_us,
                             GstPadProbeCallback inject, ReinferProbe *probe)
{
    char dir[] = "/tmp/nvinfer-tracked-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp tracked case");
    char path[256];
    snprintf(path, sizeof path, "%s/sgie.txt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write tracked config");
    if (!f)
        return;
    fprintf(f,
            "[property]\nprocess-mode=2\nnetwork-type=1\n"
            "gie-unique-id=9\noperate-on-gie-id=1\n%s"
            "custom-lib-path=%s\n"
            "parse-classifier-func-name=NvDsInferClassiferParseCustomTest\n",
            extra_cfg, NVINFER_TEST_PARSE_LIB);
    fclose(f);
    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=%u ! identity name=inject sleep-time=%u ! "
             "video/x-raw,format=NV12,width=160,height=120,framerate=30/1 ! "
             "nvinfer name=sgie config-file-path=%s ! fakesink sync=false",
             buffers, sleep_us, path);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "parse tracked contract pipeline");
    if (pipe) {
        GstElement *identity = gst_bin_get_by_name(GST_BIN(pipe), "inject");
        GstElement *sgie = gst_bin_get_by_name(GST_BIN(pipe), "sgie");
        GstPad *before = gst_element_get_static_pad(identity, "src");
        GstPad *after = gst_element_get_static_pad(sgie, "src");
        gst_pad_add_probe(before, GST_PAD_PROBE_TYPE_BUFFER, inject, probe, NULL);
        gst_pad_add_probe(after, GST_PAD_PROBE_TYPE_BUFFER, count_tracked_labels, probe, NULL);
        gboolean got_eos = wait_for_eos(pipe, "tracked contract EOS");
        if (got_eos && probe && probe->track_retention) {
            CHECK(probe->gate_wait_entered(1, 5000),
                  "first classifier starts and stays gated through backlog saturation");
            GThread *stopper = g_thread_new("stop-tracked", stop_tracked_pipeline, pipe);
            for (guint i = 1; i < 8; i++) {
                if (!probe->held_buffers[i])
                    break;
                CHECK(wait_for_task_buffer_release(probe->held_buffers[i]),
                      "source shutdown cancels queued classifier input reference");
            }
            probe->gate_release_through(INT_MAX);
            g_thread_join(stopper);
        }
        else {
            /* Release even after an EOS/error timeout, before NULL joins the worker. */
            if (probe && probe->gate_release_through)
                probe->gate_release_through(INT_MAX);
            gst_element_set_state(pipe, GST_STATE_NULL);
        }
        gst_object_unref(before);
        gst_object_unref(after);
        gst_object_unref(identity);
        gst_object_unref(sgie);
        gst_object_unref(pipe);
    }
    g_clear_error(&err);
    unlink(path);
    rmdir(dir);
}

static void test_tracked_history_contracts(void)
{
    void *lib = dlopen(NVINFER_TEST_PARSE_LIB, RTLD_NOW | RTLD_LOCAL);
    CHECK(lib != NULL, "open classifier history fixture");
    if (!lib)
        return;
    void (*reset_calls)(void) = dlsym(lib, "NvDsInferTestResetClassifierCalls");
    int (*calls)(void) = dlsym(lib, "NvDsInferTestClassifierCalls");
    void (*label_by_call)(int) = dlsym(lib, "NvDsInferTestClassifierLabelByCall");
    void (*gate_reset)(void) = dlsym(lib, "NvDsInferTestClassifierGateReset");
    void (*gate_release)(int) = dlsym(lib, "NvDsInferTestClassifierGateReleaseThrough");
    int (*gate_wait_entered)(int, int) = dlsym(lib, "NvDsInferTestClassifierGateWaitEntered");
    int (*gate_wait_completed)(int, int) = dlsym(lib, "NvDsInferTestClassifierGateWaitCompleted");
    CHECK(reset_calls && calls && label_by_call && gate_reset && gate_release &&
              gate_wait_entered && gate_wait_completed,
          "history fixture controls available");
    if (!reset_calls || !calls || !label_by_call || !gate_reset || !gate_release ||
        !gate_wait_entered || !gate_wait_completed) {
        dlclose(lib);
        return;
    }
    ReinferProbe p = {0};
    reset_calls();
    p.grow_on_fourth = TRUE;
    run_tracked_case("", 4, 0, inject_tracked_object, &p);
    CHECK(p.frames == 4 && p.classified == 4 && calls() == 2,
          "default cache retains unchanged object and reinfers after >20% area growth");

    reset_calls();
    p = (ReinferProbe){0};
    label_by_call(1);
    run_tracked_case("secondary-reinfer-interval=3\n", 3, 0, inject_two_sources, &p);
    CHECK(p.frames == 3 && calls() == 3,
          "source frame clocks independently reinfer at delta 4 but not at delta 3");
    CHECK(p.label_ids[0] == 1 && p.label_ids[1] == 1 && p.label_ids[2] == 3 &&
              p.second_label_ids[0] == 2 && p.second_label_ids[1] == 2 &&
              p.second_label_ids[2] == 2,
          "source 0 reinfers on frame 5 while source 1 retains frame 1 result");
    label_by_call(0);

    for (guint i = 0; i < 2; i++) {
        reset_calls();
        p = (ReinferProbe){0};
        p.reset_event_type = i == 0 ? GST_NVEVENT_PAD_DELETED : GST_NVEVENT_STREAM_EOS;
        run_tracked_case("", 3, 0, inject_tracked_object, &p);
        CHECK(p.frames == 3 && calls() == 2,
              "source removal/EOS clears tracked classifier history before ID reuse");
    }

    reset_calls();
    gate_reset();
    p = (ReinferProbe){0};
    p.changing_ids = TRUE;
    p.track_retention = TRUE;
    p.gate_wait_entered = gate_wait_entered;
    p.gate_release_through = gate_release;
    run_tracked_case("classifier-async-mode=1\n", 20, 0, inject_tracked_object, &p);
    CHECK(p.frames == 20 && calls() == 1,
          "gated async worker forwards all frames while bounding unique-ID backlog to eight");
    CHECK(p.retained_at_output == 8,
          "exactly eight forwarded GstBuffers keep an async worker reference at saturation");
    release_tracked_buffers(&p);

    reset_calls();
    label_by_call(1);
    gate_reset();
    p = (ReinferProbe){0};
    p.deterministic_reuse = TRUE;
    p.reset_event_type = GST_NVEVENT_PAD_DELETED;
    p.gate_wait_entered = gate_wait_entered;
    p.gate_wait_completed = gate_wait_completed;
    p.gate_release_through = gate_release;
    p.frame_numbers[0] = 1;
    p.frame_numbers[1] = 1;
    p.frame_numbers[2] = 2;
    p.frame_numbers[3] = 3;
    run_tracked_case("classifier-async-mode=1\n", 4, 0, inject_tracked_object, &p);
    CHECK(p.frames == 4 && calls() == 2 && p.label_ids[2] == 0 && p.label_ids[3] == 2,
          "completed old-generation result is rejected after source ID and frame number reuse");
    release_tracked_buffers(&p);
    label_by_call(0);
    dlclose(lib);
}

static void test_tracked_async_classifier(void)
{
    void *lib = dlopen(NVINFER_TEST_PARSE_LIB, RTLD_NOW | RTLD_LOCAL);
    CHECK(lib != NULL, "open async classifier fixture");
    if (!lib)
        return;
    void (*reset_calls)(void) = dlsym(lib, "NvDsInferTestResetClassifierCalls");
    void (*set_delay)(int) = dlsym(lib, "NvDsInferTestClassifierDelay");
    int (*calls)(void) = dlsym(lib, "NvDsInferTestClassifierCalls");
    CHECK(reset_calls && set_delay && calls, "async fixture controls available");
    if (!reset_calls || !set_delay || !calls) {
        dlclose(lib);
        return;
    }
    reset_calls();
    set_delay(500000);
    char dir[] = "/tmp/nvinfer-async-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp async");
    char path[256];
    snprintf(path, sizeof path, "%s/sgie.txt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write async config");
    if (!f) {
        set_delay(0);
        dlclose(lib);
        return;
    }
    fprintf(f,
            "[property]\nprocess-mode=2\nnetwork-type=1\n"
            "gie-unique-id=9\noperate-on-gie-id=1\n"
            "classifier-async-mode=1\nsecondary-reinfer-interval=10\n"
            "custom-lib-path=%s\n"
            "parse-classifier-func-name=NvDsInferClassiferParseCustomTest\n",
            NVINFER_TEST_PARSE_LIB);
    fclose(f);
    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=4 ! identity sleep-time=700000 ! "
             "video/x-raw,format=NV12,width=160,height=120,framerate=30/1 ! "
             "nvinfer name=sgie config-file-path=%s ! fakesink sync=false",
             path);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "parse async secondary pipeline");
    if (pipe) {
        GstElement *sgie = gst_bin_get_by_name(GST_BIN(pipe), "sgie");
        GstPad *sink = gst_element_get_static_pad(sgie, "sink");
        GstPad *src = gst_element_get_static_pad(sgie, "src");
        ReinferProbe p = {0};
        gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, inject_tracked_object, &p, NULL);
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, count_tracked_labels, &p, NULL);
        wait_eos(pipe, "tracked async EOS");
        CHECK(p.frames == 4, "async output has four frames");
        CHECK(p.labels[0] == 0 && p.labels[1] == 1 && p.labels[2] == 1 && p.labels[3] == 1,
              "first tracked frame bypasses inference; later frames receive cached result");
        CHECK(p.first_latency_us > 0 && p.first_latency_us < 250000,
              "first buffer forwarded before 500ms classifier completes");
        CHECK(calls() == 1, "one async inference for stable tracked object");
        gst_object_unref(sink);
        gst_object_unref(src);
        gst_object_unref(sgie);
        gst_object_unref(pipe);
    }
    g_clear_error(&err);
    unlink(path);
    rmdir(dir);
    set_delay(0);
    dlclose(lib);
}

static void test_tracked_reinfer_interval(void)
{
    void *lib = dlopen(NVINFER_TEST_PARSE_LIB, RTLD_NOW | RTLD_LOCAL);
    CHECK(lib != NULL, "open classifier fixture for call count");
    if (!lib)
        return;
    void (*reset_calls)(void) = dlsym(lib, "NvDsInferTestResetClassifierCalls");
    int (*calls)(void) = dlsym(lib, "NvDsInferTestClassifierCalls");
    void (*label_by_call)(int) = dlsym(lib, "NvDsInferTestClassifierLabelByCall");
    CHECK(reset_calls && calls && label_by_call, "classifier fixture exposes call identity");
    if (!reset_calls || !calls || !label_by_call) {
        dlclose(lib);
        return;
    }
    reset_calls();
    label_by_call(1);
    char dir[] = "/tmp/nvinfer-reinfer-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp reinfer");
    char path[256];
    snprintf(path, sizeof path, "%s/sgie.txt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write reinfer config");
    if (!f) {
        dlclose(lib);
        return;
    }
    fprintf(f,
            "[property]\nprocess-mode=2\nnetwork-type=1\n"
            "gie-unique-id=9\noperate-on-gie-id=1\n"
            "secondary-reinfer-interval=3\n"
            "custom-lib-path=%s\n"
            "parse-classifier-func-name=NvDsInferClassiferParseCustomTest\n",
            NVINFER_TEST_PARSE_LIB);
    fclose(f);
    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=5 ! "
             "video/x-raw,format=NV12,width=160,height=120,framerate=30/1 ! "
             "nvinfer name=sgie config-file-path=%s ! fakesink sync=false",
             path);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "parse tracked secondary pipeline");
    if (pipe) {
        GstElement *sgie = gst_bin_get_by_name(GST_BIN(pipe), "sgie");
        GstPad *sink = gst_element_get_static_pad(sgie, "sink");
        GstPad *src = gst_element_get_static_pad(sgie, "src");
        ReinferProbe p = {0};
        gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, inject_tracked_object, &p, NULL);
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, count_tracked_labels, &p, NULL);
        wait_eos(pipe, "tracked reinfer EOS");
        CHECK(p.frames == 5 && p.classified == 5,
              "tracked classifier label persists through skipped frames");
        CHECK(calls() == 2, "interval 3 reinfers after frame 4, on source frame 5");
        CHECK(p.label_ids[0] == 1 && p.label_ids[1] == 1 && p.label_ids[2] == 1 &&
                  p.label_ids[3] == 1 && p.label_ids[4] == 2,
              "source frames 1-4 retain first result and frame 5 receives second result");
        gst_object_unref(sink);
        gst_object_unref(src);
        gst_object_unref(sgie);
        gst_object_unref(pipe);
    }
    g_clear_error(&err);
    unlink(path);
    rmdir(dir);
    label_by_call(0);
    dlclose(lib);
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
    test_secondary_detector_parent_and_roi();
    test_secondary_detector_roi_filter_contract();
    test_zero_bottom_offset_frame_boundary();
    test_engine_dummy_attaches_parser_bbox();
    test_gst_dummy_custom_lib();
    test_gst_relative_custom_lib_path();
    test_tracked_reinfer_interval();
    test_tracked_async_classifier();
    test_tracked_history_contracts();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinfer_custom_parser: all checks passed\n");
    return 0;
}
