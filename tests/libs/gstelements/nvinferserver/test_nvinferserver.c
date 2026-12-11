/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvinferserver (packet nvinferserver).
 *
 * Derived BEFORE implementation from:
 *   DS 9.1 Gst-nvinferserver GObject table (open gstnvinferserver.cpp /
 *     gstnvinferserver.h) and public plugin docs
 *     (DS_plugin_gst-nvinferserver.html):
 *       unique-id, process-mode, config-file-path, batch-size,
 *       infer-on-gie-id, infer-on-class-ids, interval, input-tensor-meta,
 *       raw-output-generated-callback, raw-output-generated-userdata
 *   Frozen includes/nvdsinferserver_plugin.proto PluginControl
 *     (infer_config, input_control, output_control)
 *   Frozen includes/nvdsinferserver_config.proto InferenceConfig
 *     (unique_id, gpu_ids, max_batch_size, backend)
 *   Packet subset: YAML/pbtxt infer_config / onnx / batch
 *   Outputs: NvDsObjectMeta or NvDsInferTensorMeta (docs Outputs table)
 *
 * Dummy path (no ONNX / no MGX) must factory-make, PLAYING→EOS, and attach
 * NvDsBatchMeta + NvDsObjectMeta. Live ONNX is test_nvinferserver_live.
 */
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "gstnvinferserver.h"
#include "nvdsmeta.h"
#include "nvinferserver_cfg.h"

static int g_fail;

/* includes/nvdsmeta.h does not promise the acquire calls never return NULL;
 * -Wl,--wrap lets a test make them come back empty. */
static int g_no_frame_meta, g_no_obj_meta;
NvDsFrameMeta *__real_nvds_acquire_frame_meta_from_pool(NvDsBatchMeta *b);
NvDsFrameMeta *__wrap_nvds_acquire_frame_meta_from_pool(NvDsBatchMeta *b);
NvDsFrameMeta *__wrap_nvds_acquire_frame_meta_from_pool(NvDsBatchMeta *b)
{
    return g_no_frame_meta ? NULL : __real_nvds_acquire_frame_meta_from_pool(b);
}
NvDsObjectMeta *__real_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *b);
NvDsObjectMeta *__wrap_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *b);
NvDsObjectMeta *__wrap_nvds_acquire_obj_meta_from_pool(NvDsBatchMeta *b)
{
    return g_no_obj_meta ? NULL : __real_nvds_acquire_obj_meta_from_pool(b);
}
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstElement *make_inf(void)
{
    GstElement *e = gst_element_factory_make("nvinferserver", NULL);
    CHECK(e != NULL, "nvinferserver factory");
    return e;
}

/* DS 9.1 GObject properties (open gstnvinferserver.cpp). */
static const char *k_md_props[] = {
    "unique-id",
    "process-mode",
    "config-file-path",
    "batch-size",
    "infer-on-gie-id",
    "infer-on-class-ids",
    "interval",
    "input-tensor-meta",
    "raw-output-generated-callback",
    "raw-output-generated-userdata",
};

static void test_factory_name(void)
{
    GstElement *e = make_inf();
    if (e)
        gst_object_unref(e);
}

static void test_md_property_names_present(void)
{
    GstElement *e = make_inf();
    if (!e)
        return;
    GObjectClass *klass = G_OBJECT_GET_CLASS(e);
    for (size_t i = 0; i < G_N_ELEMENTS(k_md_props); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, k_md_props[i]);
        CHECK(ps != NULL, k_md_props[i]);
    }
    /* nvinfer-only / invented keys must not appear. */
    CHECK(g_object_class_find_property(klass, "onnx-backend") == NULL, "no invented GObject key");
    CHECK(g_object_class_find_property(klass, "model-engine-file") == NULL,
          "no nvinfer model-engine-file");
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_inf();
    if (!e)
        return;
    guint uid = 99, batch = 99, interval = 99, pmode = 99;
    gint gie = 0;
    gboolean itm = TRUE;
    gchar *cfg = (gchar *)"x", *ids = (gchar *)"x";
    gpointer cb = (gpointer)1, ud = (gpointer)1;
    g_object_get(e, "unique-id", &uid, "batch-size", &batch, "interval", &interval, "process-mode",
                 &pmode, "infer-on-gie-id", &gie, "input-tensor-meta", &itm, "config-file-path",
                 &cfg, "infer-on-class-ids", &ids, "raw-output-generated-callback", &cb,
                 "raw-output-generated-userdata", &ud, NULL);
    CHECK(uid == 0, "unique-id default 0");
    CHECK(batch == 0, "batch-size default 0");
    CHECK(interval == 0, "interval default 0");
    CHECK(pmode == 0, "process-mode default none");
    CHECK(gie == -1, "infer-on-gie-id default -1");
    CHECK(itm == FALSE, "input-tensor-meta default false");
    CHECK(cfg && cfg[0] == 0, "config-file-path default empty");
    CHECK(ids && ids[0] == 0, "infer-on-class-ids default empty");
    CHECK(cb == NULL, "raw-output-generated-callback default NULL");
    CHECK(ud == NULL, "raw-output-generated-userdata default NULL");
    g_free(cfg);
    g_free(ids);
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_inf();
    if (!e)
        return;
    guint uid = 0, batch = 0, interval = 0, pmode = 0;
    gint gie = 0;
    gboolean itm = FALSE;
    gchar *ids = NULL;
    gpointer cb = NULL, ud = NULL;
    g_object_set(e, "unique-id", 7, "batch-size", 4, "interval", 2, "process-mode", 1,
                 "infer-on-gie-id", 3, "input-tensor-meta", TRUE, "infer-on-class-ids", "0:2:3",
                 "raw-output-generated-callback", (gpointer)0x11, "raw-output-generated-userdata",
                 (gpointer)0x22, NULL);
    g_object_get(e, "unique-id", &uid, "batch-size", &batch, "interval", &interval, "process-mode",
                 &pmode, "infer-on-gie-id", &gie, "input-tensor-meta", &itm, "infer-on-class-ids",
                 &ids, "raw-output-generated-callback", &cb, "raw-output-generated-userdata", &ud,
                 NULL);
    CHECK(uid == 7, "unique-id roundtrip");
    CHECK(batch == 4, "batch-size roundtrip");
    CHECK(interval == 2, "interval roundtrip");
    CHECK(pmode == 1, "process-mode full-frame");
    CHECK(gie == 3, "infer-on-gie-id roundtrip");
    CHECK(itm == TRUE, "input-tensor-meta roundtrip");
    CHECK(ids && strstr(ids, "0") && strstr(ids, "2") && strstr(ids, "3"),
          "infer-on-class-ids roundtrip");
    CHECK(cb == (gpointer)0x11, "callback roundtrip");
    CHECK(ud == (gpointer)0x22, "userdata roundtrip");
    g_free(ids);
    gst_object_unref(e);
}

static void test_caps_templates(void)
{
    GstElement *e = make_inf();
    if (!e)
        return;
    GstPad *sink = gst_element_get_static_pad(e, "sink");
    GstPad *src = gst_element_get_static_pad(e, "src");
    CHECK(sink && src, "pads");
    GstCaps *sc = gst_pad_query_caps(sink, NULL);
    gchar *s = gst_caps_to_string(sc);
    CHECK(s && strstr(s, "NV12"), "sink NV12");
    CHECK(s && strstr(s, "RGBA"), "sink RGBA");
    g_free(s);
    gst_caps_unref(sc);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(e);
}

static void test_cfg_pbtxt_subset(void)
{
    char dir[] = "/tmp/nvinferserver-cfg-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp pbtxt");
    char path[256];
    snprintf(path, sizeof path, "%s/pgie.pbtxt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write pbtxt");
    if (!f)
        return;
    fprintf(f, "infer_config {\n"
               "  unique_id: 1\n"
               "  gpu_ids: [0]\n"
               "  max_batch_size: 4\n"
               "  backend {\n"
               "    onnx: \"tiny_add.onnx\"\n"
               "  }\n"
               "}\n"
               "input_control {\n"
               "  process_mode: PROCESS_MODE_FULL_FRAME\n"
               "  operate_on_gie_id: -1\n"
               "  interval: 1\n"
               "}\n"
               "this_key_is_not_in_the_subset: 1\n");
    fclose(f);

    NvInferServerCfg cfg;
    nvinferserver_cfg_init(&cfg);
    GError *err = NULL;
    CHECK(nvinferserver_cfg_parse(&cfg, path, &err), "parse pbtxt");
    if (err) {
        fprintf(stderr, "pbtxt parse: %s\n", err->message);
        g_clear_error(&err);
    }
    CHECK(cfg.unique_id == 1, "pbtxt unique_id");
    CHECK(cfg.batch_size == 4, "pbtxt max_batch_size");
    CHECK(cfg.gpu_id == 0, "pbtxt gpu_ids[0]");
    CHECK(cfg.interval == 1, "pbtxt interval");
    CHECK(cfg.process_mode == 1, "pbtxt PROCESS_MODE_FULL_FRAME");
    CHECK(cfg.onnx_file[0] && strstr(cfg.onnx_file, "tiny_add.onnx"), "pbtxt onnx");
    nvinferserver_cfg_clear(&cfg);

    GstElement *e = make_inf();
    if (!e)
        return;
    g_object_set(e, "config-file-path", path, NULL);
    guint uid = 0, batch = 0, interval = 0, pmode = 0;
    gchar *got = NULL;
    g_object_get(e, "unique-id", &uid, "batch-size", &batch, "interval", &interval, "process-mode",
                 &pmode, "config-file-path", &got, NULL);
    CHECK(uid == 1, "unique-id from infer_config.unique_id");
    CHECK(batch == 4, "batch-size from infer_config.max_batch_size");
    CHECK(interval == 1, "interval from input_control");
    CHECK(pmode == 1, "process-mode from input_control");
    CHECK(got && strstr(got, "pgie.pbtxt"), "config-file-path stored");
    g_free(got);
    gst_object_unref(e);
}

static void test_cfg_yaml_subset(void)
{
    char dir[] = "/tmp/nvinferserver-yml-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp yaml");
    char path[256];
    snprintf(path, sizeof path, "%s/pgie.yaml", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write yaml");
    if (!f)
        return;
    fprintf(f, "infer_config:\n"
               "  unique_id: 2\n"
               "  gpu_ids: [1]\n"
               "  max_batch_size: 8\n"
               "  onnx: model.onnx\n"
               "  batch: 8\n"
               "input_control:\n"
               "  process_mode: 2\n"
               "  operate_on_gie_id: 1\n"
               "  operate_on_class_ids: [0, 2]\n"
               "output_control:\n"
               "  output_tensor_meta: true\n");
    fclose(f);

    NvInferServerCfg cfg;
    nvinferserver_cfg_init(&cfg);
    CHECK(nvinferserver_cfg_parse(&cfg, path, NULL), "parse yaml");
    CHECK(cfg.unique_id == 2, "yaml unique_id");
    CHECK(cfg.batch_size == 8, "yaml batch / max_batch_size");
    CHECK(cfg.gpu_id == 1, "yaml gpu_ids");
    CHECK(cfg.process_mode == 2, "yaml process_mode clip objects");
    CHECK(cfg.operate_on_gie_id == 1, "yaml operate_on_gie_id");
    CHECK(cfg.output_tensor_meta == TRUE, "yaml output_tensor_meta");
    CHECK(cfg.onnx_file[0] && strstr(cfg.onnx_file, "model.onnx"), "yaml onnx");
    CHECK(cfg.n_operate_on_class_ids >= 2, "yaml operate_on_class_ids count");
    nvinferserver_cfg_clear(&cfg);

    GstElement *e = make_inf();
    if (!e)
        return;
    g_object_set(e, "config-file-path", path, NULL);
    guint uid = 0, batch = 0;
    gint gie = 0;
    gchar *ids = NULL;
    g_object_get(e, "unique-id", &uid, "batch-size", &batch, "infer-on-gie-id", &gie,
                 "infer-on-class-ids", &ids, NULL);
    CHECK(uid == 2, "yaml unique-id on element");
    CHECK(batch == 8, "yaml batch-size on element");
    CHECK(gie == 1, "yaml infer-on-gie-id");
    CHECK(ids && strstr(ids, "0") && strstr(ids, "2"), "yaml infer-on-class-ids");
    g_free(ids);
    gst_object_unref(e);
}

/* labelfile_path and num_detected_classes are postprocess keys in the
 * nvinferserver pbtxt/YAML subset. output_tensor_meta false stays false.
 * classification { selects the classifier network type. */
static void test_cfg_labelfile_and_class_count(void)
{
    char dir[] = "/tmp/nvinferserver-lbl-XXXXXX";
    char path[256];
    NvInferServerCfg cfg;
    CHECK(mkdtemp(dir) != NULL, "mkdtemp labels");
    snprintf(path, sizeof path, "%s/pgie.yaml", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write label yaml");
    if (!f)
        return;
    fprintf(f, "infer_config:\n"
               "  unique_id: 3\n"
               "postprocess:\n"
               "  labelfile_path: labels.txt\n"
               "  num_detected_classes: 11\n"
               "  classification:\n"
               "output_control:\n"
               "  output_tensor_meta: false\n");
    fclose(f);

    nvinferserver_cfg_init(&cfg);
    CHECK(cfg.labelfile_path[0] == 0, "labelfile default empty");
    CHECK(cfg.num_detected_classes == 0, "num_detected_classes default 0");
    CHECK(cfg.output_tensor_meta == FALSE, "output_tensor_meta default false");
    CHECK(nvinferserver_cfg_parse(&cfg, path, NULL), "parse labelfile yaml");
    CHECK(cfg.labelfile_path[0] && strstr(cfg.labelfile_path, dir) &&
              strstr(cfg.labelfile_path, "labels.txt"),
          "labelfile_path stored");
    CHECK(cfg.num_detected_classes == 11, "num_detected_classes stored");
    CHECK(cfg.network_type == NVINFERSERVER_NET_CLASSIFIER, "classification network");
    CHECK(cfg.output_tensor_meta == FALSE, "output_tensor_meta false stored");
    nvinferserver_cfg_clear(&cfg);
}

static void write_text(const char *path, const char *text)
{
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, path);
    if (!f)
        return;
    fputs(text, f);
    fclose(f);
}

/* infer_config.backend.triton.model_repo: the model is
 * <root>/<model_name>/1/<default_model_filename> from the Triton
 * config.pbtxt, whose first input gives the tensor name and CHW dims. */
static void test_cfg_triton_model_repo(void)
{
    char dir[] = "/tmp/nvinferserver-repo-XXXXXX";
    char path[512], want[512];
    NvInferServerCfg cfg;
    CHECK(mkdtemp(dir) != NULL, "mkdtemp repo");
    snprintf(path, sizeof path, "%s/repo/det/1", dir);
    g_mkdir_with_parents(path, 0755);
    snprintf(path, sizeof path, "%s/repo/det/config.pbtxt", dir);
    write_text(path, "name: \"det\"\n"
                     "platform: \"onnxruntime_onnx\"\n"
                     "max_batch_size: 4\n"
                     "default_model_filename: \"model.plan\" # bytes are ONNX\n"
                     "input [\n"
                     "  {\n"
                     "    name: \"images\"\n"
                     "    data_type: TYPE_FP32\n"
                     "    dims: [\n"
                     "      3,\n"
                     "      16, 24 ]\n"
                     "  }\n"
                     "]\n");
    snprintf(path, sizeof path, "%s/pgie.txt", dir);
    write_text(path, "infer_config {\n"
                     "  backend {\n"
                     "    triton {\n"
                     "      model_name: \"det\"\n"
                     "      model_repo { root: \"./repo\" }\n"
                     "    }\n"
                     "  }\n"
                     "}\n");
    nvinferserver_cfg_init(&cfg);
    CHECK(nvinferserver_cfg_parse(&cfg, path, NULL), "parse model_repo config");
    snprintf(want, sizeof want, "%s/./repo/det/1/model.plan", dir);
    CHECK(strcmp(cfg.onnx_file, want) == 0, "model path from default_model_filename");
    CHECK(strcmp(cfg.in_name, "images") == 0, "input name from config.pbtxt");
    CHECK(cfg.infer_c == 3 && cfg.infer_h == 16 && cfg.infer_w == 24,
          "input dims from config.pbtxt");

    /* No default_model_filename: no model path. */
    snprintf(path, sizeof path, "%s/repo/det/config.pbtxt", dir);
    write_text(path, "name: \"det\"\ninput [ { name: \"x\" dims: [ 1, 2, 3 ] } ]\n");
    snprintf(path, sizeof path, "%s/pgie.txt", dir);
    nvinferserver_cfg_init(&cfg);
    CHECK(nvinferserver_cfg_parse(&cfg, path, NULL), "parse without default_model_filename");
    CHECK(cfg.onnx_file[0] == 0, "no default_model_filename, no model");

    /* An explicit onnx and explicit dims win over the repository. */
    snprintf(path, sizeof path, "%s/repo/det/config.pbtxt", dir);
    write_text(path, "default_model_filename: \"model.onnx\"\n"
                     "input [ { name: \"x\" dims: [ 3, 9, 9 ] } ]\n");
    snprintf(path, sizeof path, "%s/explicit.yaml", dir);
    write_text(path, "infer_config:\n"
                     "  onnx: /abs/model.onnx\n"
                     "  model_name: det\n"
                     "  root: repo\n");
    nvinferserver_cfg_init(&cfg);
    CHECK(nvinferserver_cfg_parse(&cfg, path, NULL), "parse explicit onnx");
    CHECK(strcmp(cfg.onnx_file, "/abs/model.onnx") == 0, "absolute onnx path kept");
    snprintf(path, sizeof path, "%s/dims.yaml", dir);
    write_text(path, "infer_config:\n"
                     "  model_name: det\n"
                     "  root: repo\n"
                     "  inputs:\n"
                     "    - name: data\n"
                     "      dims: [1, 3, 32, 48]\n");
    nvinferserver_cfg_init(&cfg);
    CHECK(nvinferserver_cfg_parse(&cfg, path, NULL), "parse NCHW dims");
    CHECK(cfg.infer_c == 3 && cfg.infer_h == 32 && cfg.infer_w == 48, "NCHW dims drop the batch");
    CHECK(strcmp(cfg.in_name, "data") == 0, "configured input name kept");
    CHECK(g_str_has_suffix(cfg.onnx_file, "/repo/det/1/model.onnx"), "repo model with dims");

    /* A dims entry that is not a number ends the dims: no input size. */
    snprintf(path, sizeof path, "%s/repo/det/config.pbtxt", dir);
    write_text(path, "default_model_filename: \"model.onnx\"\n"
                     "input [ { name: \"x\" dims: [ 3, -x, 9 ] } ]\n");
    snprintf(path, sizeof path, "%s/pgie.txt", dir);
    nvinferserver_cfg_init(&cfg);
    CHECK(nvinferserver_cfg_parse(&cfg, path, NULL), "parse malformed repository dims");
    CHECK(cfg.infer_h <= 0 && cfg.infer_w <= 0, "malformed dims give no input size");
}

static void test_cfg_values(void)
{
    char dir[] = "/tmp/nvinferserver-vals-XXXXXX";
    char path[256];
    NvInferServerCfg cfg;
    GError *err = NULL;
    CHECK(mkdtemp(dir) != NULL, "mkdtemp values");
    snprintf(path, sizeof path, "%s/v.yaml", dir);
    write_text(path, "infer_config:\n"
                     "  unique_id: abc\n"
                     "  gpu_ids: [-1]\n"
                     "  onnx: ''\n"
                     "  tensor_name:\n"
                     "  postprocess:\n"
                     "    segmentation {\n"
                     "input_control:\n"
                     "  process_mode: PROCESS_MODE_UNKNOWN\n"
                     "  operate_on_gie_id: x\n"
                     "  operate_on_class_ids: [1, , 3]\n"
                     "output_control:\n"
                     "  output_tensor_meta: maybe\n");
    nvinferserver_cfg_init(&cfg);
    cfg.unique_id = 7;
    cfg.gpu_id = 2;
    cfg.output_tensor_meta = TRUE;
    CHECK(nvinferserver_cfg_parse(&cfg, path, NULL), "parse odd values");
    CHECK(cfg.unique_id == 7, "non-numeric unique_id is ignored");
    CHECK(cfg.gpu_id == 2, "negative gpu id is ignored");
    CHECK(cfg.onnx_file[0] == 0, "empty onnx is no model");
    CHECK(cfg.in_name[0] == 0, "empty tensor_name is no name");
    CHECK(cfg.network_type == NVINFERSERVER_NET_SEGMENTATION, "segmentation network");
    CHECK(cfg.process_mode == NVINFERSERVER_PROCESS_NONE, "unknown process_mode is none");
    CHECK(cfg.operate_on_gie_id == -1, "non-numeric operate_on_gie_id is ignored");
    CHECK(cfg.n_operate_on_class_ids == 2 && cfg.operate_on_class_ids[1] == 3, "class id list");
    CHECK(cfg.output_tensor_meta == TRUE, "non-boolean output_tensor_meta is ignored");

    nvinferserver_cfg_parse_class_ids(&cfg, "");
    CHECK(cfg.n_operate_on_class_ids == 0, "empty class ids");
    nvinferserver_cfg_parse_class_ids(&cfg, "4;x;6");
    CHECK(cfg.n_operate_on_class_ids == 2 && cfg.operate_on_class_ids[1] == 6, "non-numeric id");
    nvinferserver_cfg_parse_class_ids(NULL, "1");
    nvinferserver_cfg_init(NULL);
    nvinferserver_cfg_clear(NULL);

    /* DS spells the mode PROCESS_MODE_FULL_FRAME; '-' and '_' are the same. */
    snprintf(path, sizeof path, "%s/mode.yaml", dir);
    write_text(path, "input_control:\n  process_mode: process-mode-clip-objects\n");
    nvinferserver_cfg_init(&cfg);
    CHECK(nvinferserver_cfg_parse(&cfg, path, NULL), "parse hyphenated process_mode");
    CHECK(cfg.process_mode == NVINFERSERVER_PROCESS_OBJECTS, "hyphenated clip-objects mode");

    CHECK(!nvinferserver_cfg_parse(NULL, path, &err) && err, "NULL cfg is an error");
    g_clear_error(&err);
    CHECK(!nvinferserver_cfg_parse(&cfg, NULL, &err) && err, "NULL path is an error");
    g_clear_error(&err);
    CHECK(!nvinferserver_cfg_parse(&cfg, "/no/such/config.txt", &err) && err,
          "unreadable config is an error");
    g_clear_error(&err);
}

static void wait_eos(GstElement *pipe, const char *tag, GstClockTime to)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, tag);
    GstMessage *msg = gst_bus_timed_pop_filtered(bus, to, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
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
    int batches;
    int frames;
    int objs;
} MetaAcc;

static GstPadProbeReturn count_meta(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    MetaAcc *acc = (MetaAcc *)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    acc->batches++;
    for (GList *f = batch->frame_meta_list; f; f = f->next) {
        NvDsFrameMeta *fm = (NvDsFrameMeta *)f->data;
        if (!fm)
            continue;
        acc->frames++;
        for (GList *o = fm->obj_meta_list; o; o = o->next) {
            NvDsObjectMeta *obj = (NvDsObjectMeta *)o->data;
            if (obj)
                acc->objs++;
        }
    }
    return GST_PAD_PROBE_OK;
}

static void test_dummy_passthrough_attaches_object_meta(void)
{
    GError *err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=4 pattern=ball ! "
                         "video/x-raw,format=NV12,width=160,height=120,framerate=30/1 ! "
                         "nvinferserver name=pgie unique-id=1 process-mode=1 ! fakesink name=sink "
                         "sync=false",
                         &err);
    CHECK(pipe != NULL, "parse dummy nvinferserver");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    CHECK(sink != NULL, "dummy sink");
    GstPad *sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    MetaAcc acc = {0, 0, 0};
    if (sinkpad)
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_meta, &acc, NULL);
    wait_eos(pipe, "dummy nvinferserver EOS", 15 * GST_SECOND);
    CHECK(acc.batches > 0, "dummy attached NvDsBatchMeta");
    CHECK(acc.objs > 0, "dummy attached NvDsObjectMeta");
    if (sinkpad)
        gst_object_unref(sinkpad);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
}

/* An unknown property id is the standard GObject warning. */
static int g_invalid_ids;
static void count_invalid(const gchar *d, GLogLevelFlags l, const gchar *m, gpointer u)
{
    (void)d;
    (void)l;
    (void)u;
    if (m && strstr(m, "invalid property id"))
        g_invalid_ids++;
}

static void test_invalid_property_id(void)
{
    GstElement *e = make_inf();
    GObjectClass *k = G_OBJECT_GET_CLASS(e);
    GParamSpec *ps = g_object_class_find_property(k, "unique-id");
    GValue v = G_VALUE_INIT;
    guint h = g_log_set_handler("GLib-GObject", G_LOG_LEVEL_WARNING, count_invalid, NULL);
    guint h2 = g_log_set_handler(NULL, G_LOG_LEVEL_WARNING, count_invalid, NULL);
    g_value_init(&v, G_TYPE_UINT);
    k->set_property(G_OBJECT(e), 999, &v, ps);
    k->get_property(G_OBJECT(e), 999, &v, ps);
    CHECK(g_invalid_ids == 2, "unknown property id warns on set and get");
    g_value_unset(&v);
    g_log_remove_handler("GLib-GObject", h);
    g_log_remove_handler(NULL, h2);
    gst_object_unref(e);
}

/* Batch meta arrives from upstream: a NULL frame entry is skipped, the real
 * frame still gets its result. The NULL node is removed again downstream so
 * the batch release only sees frames. */
static GstPadProbeReturn add_null_frame(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstBuffer *buf = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(info));
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(batch);
    NvDsMeta *m;
    (void)pad;
    (void)user;
    fm->source_frame_width = 64;
    fm->source_frame_height = 48;
    nvds_add_frame_meta_to_batch(batch, fm);
    batch->frame_meta_list = g_list_prepend(batch->frame_meta_list, NULL);
    m = gst_buffer_add_nvds_meta(buf, batch, NULL, nvds_batch_meta_copy_func,
                                 nvds_batch_meta_release_func);
    m->meta_type = NVDS_BATCH_GST_META;
    GST_PAD_PROBE_INFO_DATA(info) = buf;
    return GST_PAD_PROBE_OK;
}

static GstPadProbeReturn drop_null_frame(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(GST_PAD_PROBE_INFO_BUFFER(info));
    (void)pad;
    (void)user;
    if (batch)
        batch->frame_meta_list = g_list_remove_all(batch->frame_meta_list, NULL);
    return GST_PAD_PROBE_OK;
}

static void test_null_frame_entry(void)
{
    GstElement *pipe = gst_parse_launch(
        "videotestsrc num-buffers=1 ! video/x-raw,format=RGBA,width=64,height=48 ! "
        "identity name=up ! nvinferserver unique-id=1 process-mode=1 ! fakesink name=sink "
        "sync=false",
        NULL);
    GstElement *up, *sink;
    GstPad *src, *in;
    MetaAcc acc = {0, 0, 0};
    CHECK(pipe != NULL, "parse NULL-frame pipeline");
    if (!pipe)
        return;
    up = gst_bin_get_by_name(GST_BIN(pipe), "up");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    src = gst_element_get_static_pad(up, "src");
    in = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, add_null_frame, NULL, NULL);
    gst_pad_add_probe(in, GST_PAD_PROBE_TYPE_BUFFER, count_meta, &acc, NULL);
    gst_pad_add_probe(in, GST_PAD_PROBE_TYPE_BUFFER, drop_null_frame, NULL, NULL);
    wait_eos(pipe, "NULL frame entry EOS", 15 * GST_SECOND);
    CHECK(acc.frames == 1 && acc.objs == 1, "the real frame still gets its object");
    gst_object_unref(src);
    gst_object_unref(in);
    gst_object_unref(up);
    gst_object_unref(sink);
    gst_object_unref(pipe);
}

/* Empty meta pools: frames still flow to EOS, without a batch meta (no frame
 * meta) or without the dummy object (no object meta). */
static void run_dummy(MetaAcc *acc)
{
    GstElement *pipe = gst_parse_launch(
        "videotestsrc num-buffers=2 ! video/x-raw,format=NV12,width=64,height=48 ! "
        "nvinferserver unique-id=1 process-mode=1 ! fakesink name=sink sync=false",
        NULL);
    GstElement *sink;
    GstPad *pad;
    memset(acc, 0, sizeof *acc);
    CHECK(pipe != NULL, "parse dummy pipeline");
    if (!pipe)
        return;
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_meta, acc, NULL);
    wait_eos(pipe, "dummy pipeline EOS", 15 * GST_SECOND);
    gst_object_unref(pad);
    gst_object_unref(sink);
    gst_object_unref(pipe);
}

static void test_empty_meta_pools(void)
{
    MetaAcc acc;
    g_no_frame_meta = 1;
    run_dummy(&acc);
    g_no_frame_meta = 0;
    CHECK(acc.batches == 0, "no frame meta: frames pass without batch meta");
    g_no_obj_meta = 1;
    run_dummy(&acc);
    g_no_obj_meta = 0;
    CHECK(acc.batches == 2 && acc.frames == 2 && acc.objs == 0,
          "no object meta: frames keep their batch meta without the object");
    run_dummy(&acc);
    CHECK(acc.objs == 2, "with meta again every frame gets its object");
}

static void test_dummy_secondary_eos(void)
{
    GError *err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=4 pattern=ball ! "
                         "video/x-raw,format=NV12,width=160,height=120,framerate=30/1 ! "
                         "nvinferserver name=sgie process-mode=2 unique-id=2 infer-on-gie-id=1 ! "
                         "fakesink sync=false",
                         &err);
    CHECK(pipe != NULL, "parse dummy secondary nvinferserver");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    wait_eos(pipe, "dummy secondary nvinferserver EOS", 15 * GST_SECOND);
    gst_object_unref(pipe);
}

static int needed_has(const char *ldd, const char *lib)
{
    return ldd && strstr(ldd, lib) != NULL;
}

static void test_no_closed_link_edges(const char *self)
{
    char cmd[512];
    snprintf(cmd, sizeof cmd, "ldd %s 2>/dev/null", self);
    FILE *p = popen(cmd, "r");
    CHECK(p != NULL, "ldd");
    if (!p)
        return;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof buf - 1, p);
    buf[n] = 0;
    pclose(p);
    CHECK(!needed_has(buf, "libnvinfer.so"), "no libnvinfer");
    CHECK(!needed_has(buf, "libnvinfer_plugin"), "no libnvinfer_plugin");
    CHECK(!needed_has(buf, "libnvdsgst_inferbase"), "no libnvdsgst_inferbase");
    CHECK(!needed_has(buf, "libnvds_infer_server"), "no libnvds_infer_server");
    CHECK(!needed_has(buf, "libmigraphx_c"), "no linked libmigraphx_c (dlopen only)");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvinferserver_register(NULL), "register");
    test_factory_name();
    test_md_property_names_present();
    test_property_defaults();
    test_property_roundtrip();
    test_caps_templates();
    test_cfg_pbtxt_subset();
    test_cfg_yaml_subset();
    test_cfg_labelfile_and_class_count();
    test_cfg_triton_model_repo();
    test_cfg_values();
    test_dummy_passthrough_attaches_object_meta();
    test_dummy_secondary_eos();
    test_invalid_property_id();
    test_null_frame_entry();
    test_empty_meta_pools();
    test_no_closed_link_edges(argv[0]);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinferserver: all checks passed\n");
    return 0;
}
