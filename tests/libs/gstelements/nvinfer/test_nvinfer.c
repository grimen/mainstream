/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvinfer (packet nvinfer).
 *
 * Derived from the DS 9.1 gst-nvinfer GObject table (open gstnvinfer.cpp)
 * and nvinfer-config-keys.txt BEFORE implementation.
 *
 * CPU CI has no libmigraphx_c: property/caps/dummy passthrough must pass.
 * MGX compile/run lives in test_nvinfer_functional (SKIP when library missing).
 */
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gstnvinfer.h"
#include "nvinfer_cfg.h"
#include "nvinfer_engine.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstElement *make_inf(void)
{
    GstElement *e = gst_element_factory_make("nvinfer", NULL);
    CHECK(e != NULL, "nvinfer");
    return e;
}

/* DS 9.1 GObject properties (open gstnvinfer.cpp). */
static const char *k_md_props[] = {
    "unique-id",
    "process-mode",
    "config-file-path",
    "infer-on-gie-id",
    "infer-on-class-ids",
    "filter-out-class-ids",
    "model-engine-file",
    "batch-size",
    "interval",
    "gpu-id",
    "raw-output-file-write",
    "raw-output-generated-callback",
    "raw-output-generated-userdata",
    "output-tensor-meta",
    "output-instance-mask",
    "input-tensor-meta",
    "clip-object-outside-roi",
    "crop-objects-to-roi-boundary",
    "strongly-typed",
    "dynamic-properties",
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
    CHECK(g_object_class_find_property(klass, "onnx-backend") == NULL, "no invented GObject key");
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_inf();
    if (!e)
        return;
    guint uid = 0, batch = 0, interval = 99, gpu = 99;
    gint gie = 0;
    gboolean clip = FALSE, crop = TRUE, otm = TRUE, oim = TRUE, itm = TRUE, raw = TRUE, st = TRUE;
    gint pmode = 0;
    gchar *cfg = (gchar *)"x", *eng = (gchar *)"x", *dyn = (gchar *)"x";
    g_object_get(e, "unique-id", &uid, "batch-size", &batch, "interval", &interval, "gpu-id", &gpu,
                 "infer-on-gie-id", &gie, "process-mode", &pmode, "clip-object-outside-roi", &clip,
                 "crop-objects-to-roi-boundary", &crop, "output-tensor-meta", &otm,
                 "output-instance-mask", &oim, "input-tensor-meta", &itm, "raw-output-file-write",
                 &raw, "strongly-typed", &st, "config-file-path", &cfg, "model-engine-file", &eng,
                 "dynamic-properties", &dyn, NULL);
    CHECK(uid == 15, "unique-id default 15");
    CHECK(batch == 1, "batch-size default 1");
    CHECK(interval == 0, "interval default 0");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(gie == -1, "infer-on-gie-id default -1");
    CHECK(pmode == 1, "process-mode default primary");
    CHECK(clip == TRUE, "clip-object-outside-roi default true");
    CHECK(crop == FALSE, "crop-objects-to-roi-boundary default false");
    CHECK(otm == FALSE, "output-tensor-meta default false");
    CHECK(oim == FALSE, "output-instance-mask default false");
    CHECK(itm == FALSE, "input-tensor-meta default false");
    CHECK(raw == FALSE, "raw-output-file-write default false");
    CHECK(st == FALSE, "strongly-typed default false");
    CHECK(cfg && cfg[0] == 0, "config-file-path default empty");
    g_free(cfg);
    g_free(eng);
    g_free(dyn);
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_inf();
    if (!e)
        return;
    guint uid = 0, batch = 0, gpu = 0, interval = 0;
    gint pmode = 0, gie = 0;
    gboolean otm = FALSE;
    gchar *ids = NULL;
    g_object_set(e, "unique-id", 7, "batch-size", 4, "gpu-id", 1, "interval", 2, "process-mode", 2,
                 "infer-on-gie-id", 3, "output-tensor-meta", TRUE, "infer-on-class-ids", "0:2:3",
                 NULL);
    g_object_get(e, "unique-id", &uid, "batch-size", &batch, "gpu-id", &gpu, "interval", &interval,
                 "process-mode", &pmode, "infer-on-gie-id", &gie, "output-tensor-meta", &otm,
                 "infer-on-class-ids", &ids, NULL);
    CHECK(uid == 7, "unique-id roundtrip");
    CHECK(batch == 4, "batch-size roundtrip");
    CHECK(gpu == 1, "gpu-id roundtrip");
    CHECK(interval == 2, "interval roundtrip");
    CHECK(pmode == 2, "process-mode secondary");
    CHECK(gie == 3, "infer-on-gie-id roundtrip");
    CHECK(otm == TRUE, "output-tensor-meta roundtrip");
    CHECK(ids && strcmp(ids, "0:2:3") == 0, "infer-on-class-ids roundtrip");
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

static void test_config_known_keys(void)
{
    char dir[] = "/tmp/nvinfer-cfg-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char path[256];
    snprintf(path, sizeof path, "%s/pgie.txt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write cfg");
    if (!f)
        return;
    fprintf(f, "[property]\n"
               "gpu-id=0\n"
               "onnx-file=missing.onnx\n"
               "batch-size=4\n"
               "network-mode=2\n"
               "num-detected-classes=80\n"
               "interval=1\n"
               "gie-unique-id=1\n"
               "network-type=0\n"
               "cluster-mode=2\n"
               "net-scale-factor=0.00392156862745098\n"
               "infer-dims=3;640;640\n"
               "this-key-is-not-in-the-list=1\n"
               "\n"
               "[class-attrs-all]\n"
               "pre-cluster-threshold=0.25\n"
               "topk=20\n"
               "nms-iou-threshold=0.45\n");
    fclose(f);

    GstElement *e = make_inf();
    if (!e)
        return;
    g_object_set(e, "config-file-path", path, NULL);
    guint uid = 0, batch = 0, interval = 0;
    gchar *got = NULL;
    g_object_get(e, "unique-id", &uid, "batch-size", &batch, "interval", &interval,
                 "config-file-path", &got, NULL);
    CHECK(uid == 1, "gie-unique-id from config");
    CHECK(batch == 4, "batch-size from config");
    CHECK(interval == 1, "interval from config");
    CHECK(got && strstr(got, "pgie.txt"), "config-file-path stored");
    g_free(got);
    gst_object_unref(e);
}

/* The open A5 config corpus marks invalid numeric values as parse failures.
 * A new config file must also replace, rather than inherit, prior values. */
/* The preprocess sample sets input-tensor-meta, then a config that omits it. */
static void test_input_tensor_meta_survives_omitted_key(void)
{
    char dir[] = "/tmp/nvinfer-itm-XXXXXX";
    char path[256];
    FILE *f;
    GstElement *e;
    gboolean itm = FALSE;

    CHECK(mkdtemp(dir) != NULL, "mkdtemp itm");
    snprintf(path, sizeof path, "%s/config.txt", dir);
    f = fopen(path, "w");
    CHECK(f != NULL, "write itm cfg");
    if (!f)
        return;
    fprintf(f, "[property]\nbatch-size=4\nonnx-file=missing.onnx\n");
    fclose(f);
    e = make_inf();
    if (!e)
        return;
    g_object_set(e, "input-tensor-meta", TRUE, "config-file-path", path, NULL);
    g_object_get(e, "input-tensor-meta", &itm, NULL);
    CHECK(itm == TRUE, "input-tensor-meta survives a config that omits the key");
    f = fopen(path, "w");
    CHECK(f != NULL, "rewrite itm cfg");
    if (!f) {
        gst_object_unref(e);
        return;
    }
    fprintf(f, "[property]\nbatch-size=4\ninput-tensor-meta=0\n");
    fclose(f);
    g_object_set(e, "input-tensor-meta", TRUE, "config-file-path", path, NULL);
    g_object_get(e, "input-tensor-meta", &itm, NULL);
    CHECK(itm == FALSE, "explicit input-tensor-meta=0 in the file clears the property");
    gst_object_unref(e);
}

static void test_config_reload_and_invalid_numbers(void)
{
    char dir[] = "/tmp/nvinfer-reload-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp reload");
    char path[256];
    snprintf(path, sizeof path, "%s/config.txt", dir);
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    const char *configs[] = {
        "[property]\nbatch-size=4\ninterval=3\nclassifier-type=vehicle\n"
        "stabilize-buffer-count=2\nparse-classifier-func-name=ParseVehicle\n",
        "[property]\nbatch-size=2\n",
        "[property]\nbatch-size=-1\n",
        "[property]\nbatch-size=abc\n",
        "[property]\nbatch-size=2junk\n",
        "[property]\nbatch-size=4294967296\n",
        "[property]\ninfer-dims=3;-1;224\n",
        "[property]\nstabilize-buffer-count=-1\n",
    };
    for (guint i = 0; i < G_N_ELEMENTS(configs); i++) {
        CHECK(g_file_set_contents(path, configs[i], -1, NULL), "write config fixture");
        GError *err = NULL;
        gboolean ok = nvinfer_cfg_parse_ini(&cfg, path, &err);
        if (i < 2) {
            CHECK(ok && !err, "valid config accepted");
            CHECK(cfg.batch_size == (i == 0 ? 4u : 2u), "new batch size applied");
            CHECK(cfg.interval == (i == 0 ? 3u : 0u),
                  "omitted interval returns to default on reload");
            CHECK(strcmp(cfg.classifier_type, i == 0 ? "vehicle" : "") == 0,
                  "classifier type resets when omitted on reload");
            CHECK(strcmp(cfg.parse_classifier_func_name, i == 0 ? "ParseVehicle" : "") == 0,
                  "classifier parser name resets when omitted on reload");
            CHECK(cfg.stabilize_buffer_count == (i == 0 ? 2u : 0u),
                  "stabilization count resets when omitted on reload");
            if (i == 0) {
                CHECK(!nvinfer_cfg_buffer_stabilized(&cfg, 1), "first buffer bypasses inference");
                CHECK(!nvinfer_cfg_buffer_stabilized(&cfg, 2), "second buffer bypasses inference");
                CHECK(nvinfer_cfg_buffer_stabilized(&cfg, 3),
                      "inference starts after stabilization count");
            }
        }
        else {
            CHECK(!ok && err, "invalid numeric config rejected with error");
            CHECK(cfg.batch_size == 2 && cfg.interval == 0,
                  "failed parse preserves last valid configuration");
        }
        g_clear_error(&err);
    }
    CHECK(g_file_set_contents(
              path, "[property]\ninfer-dims=(3, 544, 960)\noffsets=(127.5, 116.28, 103.53)\n", -1,
              NULL),
          "write parenthesized lists");
    GError *list_err = NULL;
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &list_err) && !list_err,
          "Savant parenthesized lists accepted");
    CHECK(cfg.infer_c == 3 && cfg.infer_h == 544 && cfg.infer_w == 960,
          "parenthesized infer-dims applied");
    CHECK(cfg.n_offsets == 3 && cfg.offsets[0] == 127.5f && cfg.offsets[1] == 116.28f &&
              cfg.offsets[2] == 103.53f,
          "parenthesized offsets applied");
    CHECK(g_file_set_contents(path, "[property]\noffsets=(127.5,)\n", -1, NULL),
          "write single-channel tuple offset");
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &list_err) && !list_err,
          "Savant single-channel tuple offset accepted");
    CHECK(cfg.n_offsets == 1 && cfg.offsets[0] == 127.5f, "single-channel tuple offset applied");
    CHECK(g_file_set_contents(path, "[property]\noffsets=(127.5,,116.28)\n", -1, NULL),
          "write offset with empty interior value");
    CHECK(!nvinfer_cfg_parse_ini(&cfg, path, &list_err) && list_err,
          "empty interior offset remains invalid");
    g_clear_error(&list_err);
    nvinfer_cfg_clear(&cfg);

    /* The factory property must expose the same last-good config as runtime
     * state when an attempted reload fails. */
    CHECK(g_file_set_contents(path, configs[0], -1, NULL), "write first factory config");
    GstElement *e = make_inf();
    if (e) {
        g_object_set(e, "config-file-path", path, NULL);
        CHECK(g_file_set_contents(path, configs[1], -1, NULL), "write replacement factory config");
        g_object_set(e, "config-file-path", path, NULL);
        guint batch = 0, interval = 99;
        g_object_get(e, "batch-size", &batch, "interval", &interval, NULL);
        CHECK(batch == 2 && interval == 0, "factory reload replaces omitted values");

        char bad_path[256];
        snprintf(bad_path, sizeof bad_path, "%s/bad.txt", dir);
        CHECK(g_file_set_contents(bad_path, configs[2], -1, NULL), "write invalid factory config");
        g_object_set(e, "config-file-path", bad_path, NULL);
        gchar *stored_path = NULL;
        g_object_get(e, "config-file-path", &stored_path, "batch-size", &batch, NULL);
        CHECK(batch == 2 && stored_path && strcmp(stored_path, path) == 0,
              "failed factory reload retains path and values of last good config");
        g_free(stored_path);
        gst_object_unref(e);
        unlink(bad_path);
    }
    unlink(path);
    rmdir(dir);
}

/* The shipped DeepStream nvinfer YAML configs use a top-level property map
 * and class-attrs maps. The factory accepts either .yml or .yaml paths. */
static void test_yaml_config_and_atomic_reload(void)
{
    char dir[] = "/tmp/nvinfer-yaml-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp yaml");
    gchar *path = g_build_filename(dir, "pgie.yml", NULL);
    gchar *alt = g_build_filename(dir, "other.yaml", NULL);
    gchar *bad = g_build_filename(dir, "bad.yaml", NULL);
    const char *valid = "property:\n"
                        "  onnx-file: model.onnx\n"
                        "  batch-size: 4\n"
                        "  gie-unique-id: 7\n"
                        "  interval: 2\n"
                        "  infer-dims: 3;224;224\n"
                        "class-attrs-all:\n"
                        "  pre-cluster-threshold: 0.3\n";
    CHECK(g_file_set_contents(path, valid, -1, NULL), "write YAML config");
    NvInferCfg parsed;
    nvinfer_cfg_init(&parsed);
    GError *err = NULL;
    CHECK(nvinfer_cfg_parse_ini(&parsed, path, &err), "parse shipped YAML map shape");
    CHECK(!err && parsed.batch_size == 4 && parsed.unique_id == 7,
          "YAML values reach runtime config");
    gchar *model = g_build_filename(dir, "model.onnx", NULL);
    CHECK(strcmp(parsed.onnx_file, model) == 0, "YAML model path resolves from config dir");
    CHECK(parsed.infer_c == 3 && parsed.infer_h == 224 && parsed.infer_w == 224,
          "YAML infer-dims parsed");
    CHECK(parsed.precluster > 0.29f && parsed.precluster < 0.31f, "YAML class attributes parsed");
    g_free(model);
    nvinfer_cfg_clear(&parsed);
    g_clear_error(&err);
    GstElement *e = make_inf();
    if (e) {
        g_object_set(e, "config-file-path", path, NULL);
        guint batch = 0, uid = 0, interval = 0;
        gchar *stored = NULL;
        g_object_get(e, "batch-size", &batch, "unique-id", &uid, "interval", &interval,
                     "config-file-path", &stored, NULL);
        CHECK(batch == 4 && uid == 7 && interval == 2, "YAML property values applied");
        CHECK(stored && strcmp(stored, path) == 0, "YAML path accepted by factory");
        g_free(stored);

        CHECK(g_file_set_contents(alt, "property:\n  batch-size: 2\n", -1, NULL),
              "write .yaml config");
        g_object_set(e, "config-file-path", alt, NULL);
        g_object_get(e, "batch-size", &batch, "config-file-path", &stored, NULL);
        CHECK(batch == 2 && stored && strcmp(stored, alt) == 0, ".yaml extension accepted");
        g_free(stored);

        CHECK(g_file_set_contents(bad, "property:\n  batch-size: bogus\n", -1, NULL),
              "write invalid YAML config");
        g_object_set(e, "config-file-path", bad, NULL);
        g_object_get(e, "batch-size", &batch, "config-file-path", &stored, NULL);
        CHECK(batch == 2 && stored && strcmp(stored, alt) == 0,
              "invalid YAML reload preserves last good values and path");
        g_free(stored);
        gst_object_unref(e);
    }
    unlink(path);
    unlink(alt);
    unlink(bad);
    rmdir(dir);
    g_free(path);
    g_free(alt);
    g_free(bad);
}

/* The A2 contract includes keys that affect model outputs and class filters.
 * Until those behaviors exist, a config using them cannot succeed silently. */
static void test_unsupported_config_key_gate(void)
{
    char dir[] = "/tmp/nvinfer-keys-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp key gate");
    gchar *path = g_build_filename(dir, "config.txt", NULL);
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    GError *err = NULL;
    CHECK(g_file_set_contents(path, "[property]\nbatch-size=4\n", -1, NULL),
          "write baseline config");
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "parse baseline config");
    g_clear_error(&err);
    const char *unsupported[] = {
        "[property]\nbatch-size=2\nmodel-file=model.caffemodel\n",
        "[property]\nmodel-engine-file=model.engine\n",
        "[property]\nlayer-device-precision=output:fp16:gpu\n",
        "[property]\nmaintain-aspect-ratio=maybe\n",
        "[class-attrs-0]\nnms-iou-threshold=1.5\n",
    };
    for (guint i = 0; i < G_N_ELEMENTS(unsupported); i++) {
        CHECK(g_file_set_contents(path, unsupported[i], -1, NULL), "write unsupported config");
        CHECK(!nvinfer_cfg_parse_ini(&cfg, path, &err) && err,
              "behavior-changing unsupported key is rejected");
        CHECK(cfg.batch_size == 4, "rejected key preserves last valid config");
        g_clear_error(&err);
    }
    /* output-instance-mask is portable. A successful parse replaces cfg, so
     * this stays after the rejection loop and repeats batch-size. */
    CHECK(g_file_set_contents(path, "[property]\nbatch-size=4\noutput-instance-mask=true\n", -1,
                              NULL),
          "write instance-mask config");
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err) && cfg.output_instance_mask &&
              cfg.batch_size == 4,
          "output-instance-mask is accepted and keeps batch-size");
    g_clear_error(&err);
    CHECK(g_file_set_contents(path, "[property]\nbatch-size=4\ninput-tensor-meta=true\n", -1, NULL),
          "write supported tensor-meta config");
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err) && cfg.input_tensor_meta,
          "input tensor metadata config is supported");
    g_clear_error(&err);
    CHECK(
        g_file_set_contents(path, "[property]\nbatch-size=4\noutput-tensor-meta=true\n", -1, NULL),
        "write output tensor metadata config");
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err) && cfg.output_tensor_meta,
          "output tensor metadata config is supported");
    g_clear_error(&err);
    CHECK(g_file_set_contents(path,
                              "[property]\nbatch-size=3\nenable-dla=1\n"
                              "use-dla-core=0\nmaintain-aspect-ratio=true\n",
                              -1, NULL),
          "write AMD no-op config");
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "DLA controls are accepted no-ops");
    CHECK(cfg.batch_size == 3, "supported field still applies alongside DLA controls");
    CHECK(cfg.maintain_aspect, "boolean config accepts complete YAML-style true");
    g_clear_error(&err);
    CHECK(g_file_set_contents(path,
                              "[property]\nonnx-file=model.onnx\n"
                              "tlt-model-key=nvidia_tao\nbatch-size=4\n",
                              -1, NULL),
          "write onnx config that also carries tlt-model-key");
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err) && !err,
          "tlt-model-key does not reject onnx-file");
    CHECK(g_str_has_suffix(cfg.onnx_file, "model.onnx"), "onnx-file kept beside tlt-model-key");
    CHECK(cfg.batch_size == 4, "onnx config fields apply beside tlt-model-key");
    g_clear_error(&err);
    cfg.batch_size = 9;
    CHECK(
        g_file_set_contents(path, "[property]\ntlt-model-key=nvidia_tao\nbatch-size=2\n", -1, NULL),
        "write tlt-model-key without a model");
    CHECK(!nvinfer_cfg_parse_ini(&cfg, path, &err) && err,
          "tlt-model-key without onnx-file is rejected");
    CHECK(cfg.batch_size == 9, "rejected tlt-model-key preserves the last config");
    g_clear_error(&err);
    /* Savant writes the ONNX input layer on uff-input-blob-name and an empty
     * layer-device-precision list, beside onnx-file and a generated .engine
     * name. Those two keys must not reject the portable model. */
    CHECK(g_file_set_contents(path,
                              "[property]\n"
                              "onnx-file=resnet34_peoplenet.onnx\n"
                              "uff-input-blob-name=input_1:0\n"
                              "model-engine-file=resnet34_peoplenet.onnx_b1_gpu0_fp16.engine\n"
                              "layer-device-precision=\n"
                              "batch-size=1\n"
                              "workspace-size=6144\n"
                              "output-blob-names=output_bbox/BiasAdd:0;output_cov/Sigmoid:0\n"
                              "num-detected-classes=3\n",
                              -1, NULL),
          "write Savant-shaped onnx config");
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err) && !err, "Savant-shaped onnx config parses");
    CHECK(g_str_has_suffix(cfg.onnx_file, "resnet34_peoplenet.onnx"),
          "onnx-file kept beside uff-input-blob-name");
    CHECK(g_str_has_suffix(cfg.engine_file, "resnet34_peoplenet.onnx_b1_gpu0_fp16.engine"),
          "generated engine name kept beside onnx-file");
    CHECK(cfg.batch_size == 1, "batch-size applies on the Savant-shaped config");
    CHECK(cfg.num_classes == 3, "num-detected-classes applies on the Savant-shaped config");
    CHECK(cfg.n_output_blob_names == 2, "PeopleNet output-blob-names are kept");
    CHECK(strcmp(cfg.output_blob_names[0], "output_bbox/BiasAdd:0") == 0, "bbox head name kept");
    CHECK(strcmp(cfg.output_blob_names[1], "output_cov/Sigmoid:0") == 0, "coverage head name kept");
    g_clear_error(&err);
    cfg.batch_size = 9;
    CHECK(g_file_set_contents(path, "[property]\nuff-input-order=0\nbatch-size=2\n", -1, NULL),
          "write uff-input-order");
    CHECK(!nvinfer_cfg_parse_ini(&cfg, path, &err) && err, "uff-input-order stays rejected");
    CHECK(cfg.batch_size == 9, "rejected uff-input-order preserves the last config");
    g_clear_error(&err);
    nvinfer_cfg_clear(&cfg);
    unlink(path);
    rmdir(dir);
    g_free(path);
}

/* DeepStream's object ROI controls must survive both INI parsing and validation.
 * An invalid value must preserve the previous complete configuration. */
static void test_secondary_controls(void)
{
    char dir[] = "/tmp/nvinfer-sgie-keys-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp secondary config");
    gchar *path = g_build_filename(dir, "config.txt", NULL);
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    CHECK(cfg.secondary_reinfer_interval == G_MAXINT,
          "default secondary classifier retains a stable tracked result");
    CHECK(g_file_set_contents(path,
                              "[property]\nprocess-mode=2\nclassifier-async-mode=1\n"
                              "secondary-reinfer-interval=3\nroi-top-offset=10\n"
                              "roi-bottom-offset=20\nclip-object-outside-roi=1\n"
                              "crop-objects-to-roi-boundary=1\n"
                              "[class-attrs-7]\nroi-top-offset=25\nroi-bottom-offset=5\n"
                              "[class-attrs-8]\nroi-top-offset=40\nroi-bottom-offset=15\n",
                              -1, NULL),
          "write secondary config");
    GError *err = NULL;
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "parse secondary controls");
    g_clear_error(&err);
    CHECK(cfg.classifier_async_mode && cfg.secondary_reinfer_interval == 3,
          "secondary classifier scheduling parsed");
    CHECK(cfg.roi_top_offset == 10 && cfg.roi_bottom_offset == 20, "secondary ROI bounds parsed");
    CHECK(cfg.clip_object_outside_roi && cfg.crop_objects_to_roi_boundary,
          "secondary ROI flags parsed");
    CHECK((cfg.class_attrs[7].mask & NVINFER_CLASS_ROI_TOP) &&
              (cfg.class_attrs[7].mask & NVINFER_CLASS_ROI_BOTTOM) &&
              cfg.class_attrs[7].roi_top_offset == 25 &&
              cfg.class_attrs[7].roi_bottom_offset == 5 &&
              cfg.class_attrs[8].roi_top_offset == 40 && cfg.class_attrs[8].roi_bottom_offset == 15,
          "INI class ROI overrides remain separate from property defaults");
    gchar *yaml = g_build_filename(dir, "config.yml", NULL);
    CHECK(g_file_set_contents(yaml,
                              "property:\n  roi-top-offset: 10\n  roi-bottom-offset: 20\n"
                              "class-attrs-7:\n  roi-top-offset: 25\n  roi-bottom-offset: 5\n"
                              "class-attrs-8:\n  roi-top-offset: 40\n  roi-bottom-offset: 15\n",
                              -1, NULL),
          "write per-class ROI YAML");
    NvInferCfg yaml_cfg;
    nvinfer_cfg_init(&yaml_cfg);
    CHECK(nvinfer_cfg_parse_ini(&yaml_cfg, yaml, &err), "parse per-class ROI YAML");
    CHECK(yaml_cfg.class_attrs[7].roi_top_offset == 25 &&
              yaml_cfg.class_attrs[8].roi_top_offset == 40 &&
              yaml_cfg.class_attrs[7].roi_bottom_offset == 5 &&
              yaml_cfg.class_attrs[8].roi_bottom_offset == 15,
          "YAML class ROI filters remain distinct");
    g_clear_error(&err);
    nvinfer_cfg_clear(&yaml_cfg);
    CHECK(g_file_set_contents(path, "[property]\nprocess-mode=2\nsecondary-reinfer-interval=-1\n",
                              -1, NULL),
          "write invalid reinfer interval");
    CHECK(!nvinfer_cfg_parse_ini(&cfg, path, &err) && err,
          "negative secondary-reinfer-interval rejected");
    CHECK(cfg.secondary_reinfer_interval == 3, "invalid config is atomic");
    g_clear_error(&err);
    nvinfer_cfg_clear(&cfg);
    unlink(path);
    unlink(yaml);
    rmdir(dir);
    g_free(path);
    g_free(yaml);
}

/* The open nvinfer parser limits enum values to defined modes. A malformed
 * class filter must not silently turn into a different, broader filter. */
static void test_config_enum_and_class_filter_validation(void)
{
    char dir[] = "/tmp/nvinfer-config-domain-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp config domain");
    const char *bad[] = {
        "cluster-mode=5",
        "process-mode=3",
        "network-mode=3",
        "network-mode=4",
        "network-type=99",
        "model-color-format=3",
        "network-input-order=2",
        "operate-on-class-ids=0;bad;2",
        "filter-out-class-ids=0;bad;2",
        "operate-on-class-ids=0;-1;2",
    };
    const char *yaml_bad[] = {
        "cluster-mode: 5",
        "process-mode: 3",
        "network-mode: 3",
        "network-mode: 4",
        "network-type: 99",
        "model-color-format: 3",
        "network-input-order: 2",
        "operate-on-class-ids: 0;bad;2",
        "filter-out-class-ids: 0;bad;2",
        "operate-on-class-ids: 0;-1;2",
    };
    for (guint format = 0; format < 2; format++) {
        gchar *path = g_build_filename(dir, format ? "config.yaml" : "config.txt", NULL);
        NvInferCfg cfg;
        nvinfer_cfg_init(&cfg);
        GError *err = NULL;
        CHECK(g_file_set_contents(path,
                                  format ? "property:\n  batch-size: 4\n  network-type: 100\n"
                                           "  cluster-mode: 4\n  process-mode: 2\n"
                                           "  operate-on-class-ids: 0;2\n"
                                         : "[property]\nbatch-size=4\nnetwork-type=100\n"
                                           "cluster-mode=4\nprocess-mode=2\n"
                                           "operate-on-class-ids=0;2\n",
                                  -1, NULL),
              "write last-good config");
        CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err) && !err, "parse last-good config");
        CHECK(cfg.network_type == 100 && cfg.cluster_mode == 4 && cfg.process_mode == 2 &&
                  cfg.n_operate_on_class_ids == 2 && cfg.operate_on_class_ids[1] == 2,
              "defined enum endpoints and class filter accepted");
        for (guint i = 0; i < G_N_ELEMENTS(bad); i++) {
            gchar *contents = g_strdup_printf(format ? "property:\n  %s\n" : "[property]\n%s\n",
                                              format ? yaml_bad[i] : bad[i]);
            CHECK(g_file_set_contents(path, contents, -1, NULL), "write invalid domain config");
            CHECK(!nvinfer_cfg_parse_ini(&cfg, path, &err) && err,
                  "undefined enum or malformed class filter rejected");
            CHECK(cfg.batch_size == 4 && cfg.network_type == 100 && cfg.process_mode == 2 &&
                      cfg.n_operate_on_class_ids == 2,
                  "invalid domain reload keeps last-good config");
            g_clear_error(&err);
            g_free(contents);
        }
        nvinfer_cfg_clear(&cfg);
        unlink(path);
        g_free(path);
    }
    rmdir(dir);
}

static void test_output_blob_selection(void)
{
    char dir[] = "/tmp/nvinfer-outputs-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp output selection");
    gchar *path = g_build_filename(dir, "config.txt", NULL);
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    GError *err = NULL;
    CHECK(g_file_set_contents(path, "[property]\noutput-blob-names=scores;boxes\n", -1, NULL),
          "write output selection config");
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err) && !err, "output names accepted");
    ProviderTensor outputs[3] = {{.name = "boxes"}, {.name = "classes"}, {.name = "scores"}};
    ProviderTensor *selected = NULL;
    int32_t n_selected = 0;
    CHECK(nvinfer_cfg_select_outputs(&cfg, outputs, 3, &selected, &n_selected),
          "configured outputs are present");
    CHECK(n_selected == 2 && selected && strcmp(selected[0].name, "scores") == 0 &&
              strcmp(selected[1].name, "boxes") == 0,
          "selected outputs follow configured order and omit unused outputs");
    g_free(selected);
    CHECK(!nvinfer_cfg_select_outputs(&cfg, outputs, 1, &selected, &n_selected),
          "missing configured output fails selection");
    CHECK(g_file_set_contents(path, "[property]\noutput-blob-names=boxes;boxes\n", -1, NULL),
          "write duplicate output names");
    CHECK(!nvinfer_cfg_parse_ini(&cfg, path, &err) && err,
          "duplicate output names are rejected atomically");
    CHECK(cfg.n_output_blob_names == 2 && strcmp(cfg.output_blob_names[0], "scores") == 0,
          "failed output reload keeps last valid selection");
    g_clear_error(&err);
    nvinfer_cfg_clear(&cfg);
    unlink(path);
    rmdir(dir);
    g_free(path);
}

static void test_tensor_file_config(void)
{
    char dir[] = "/tmp/nvinfer-tensor-files-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp tensor files");
    gchar *path = g_build_filename(dir, "config.yaml", NULL);
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    GError *err = NULL;
    const char *valid = "property:\n"
                        "  output-blob-names: scores;boxes\n"
                        "  dump-input-tensor: 1\n"
                        "  dump-output-tensor: 1\n"
                        "  raw-output-file-write: true\n"
                        "  overwrite-input-tensor: 1\n"
                        "  ip-tensor-file: input.bin\n"
                        "  overwrite-output-tensor: 1\n"
                        "  op-tensor-files: scores.bin;boxes.bin\n";
    CHECK(g_file_set_contents(path, valid, -1, NULL), "write tensor file config");
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err) && !err,
          "tensor dump and overwrite keys accepted together");
    gchar *input = g_build_filename(dir, "input.bin", NULL);
    gchar *scores = g_build_filename(dir, "scores.bin", NULL);
    CHECK(cfg.dump_input_tensor && cfg.dump_output_tensor && cfg.overwrite_input_tensor &&
              cfg.overwrite_output_tensor && cfg.raw_output_file_write,
          "tensor IO switches reach runtime config");
    CHECK(strcmp(cfg.ip_tensor_file, input) == 0 && cfg.n_op_tensor_files == 2 &&
              strcmp(cfg.op_tensor_files[0], scores) == 0,
          "tensor file paths resolve relative to YAML directory");
    GstElement *element = make_inf();
    if (element) {
        gboolean raw = FALSE;
        g_object_set(element, "config-file-path", path, NULL);
        g_object_get(element, "raw-output-file-write", &raw, NULL);
        CHECK(raw, "config raw-output-file-write reaches the factory property");
        gst_object_unref(element);
    }
    const char *invalid[] = {
        "property:\n  dump-input-tensor: 2\n",
        "property:\n  raw-output-file-write: maybe\n",
        "property:\n  overwrite-input-tensor: 1\n",
        "property:\n  overwrite-output-tensor: 1\n",
        "property:\n  output-blob-names: a;b\n  overwrite-output-tensor: 1\n"
        "  op-tensor-files: only.bin\n",
    };
    for (guint i = 0; i < G_N_ELEMENTS(invalid); i++) {
        CHECK(g_file_set_contents(path, invalid[i], -1, NULL), "write invalid tensor config");
        CHECK(!nvinfer_cfg_parse_ini(&cfg, path, &err) && err, "invalid tensor IO config rejected");
        CHECK(cfg.dump_input_tensor && cfg.n_op_tensor_files == 2,
              "invalid tensor IO reload preserves prior config");
        g_clear_error(&err);
    }
    nvinfer_cfg_clear(&cfg);
    g_free(input);
    g_free(scores);
    unlink(path);
    rmdir(dir);
    g_free(path);
}

static void test_tensor_file_binary_io(void)
{
    FILE *file = tmpfile();
    CHECK(file != NULL, "open temporary tensor stream");
    if (!file)
        return;
    float source[] = {1.25f, -2.f, 3.5f};
    float restored[] = {0.f, 0.f, 0.f};
    CHECK(nvinfer_engine_tensor_file_io(source, sizeof source, FALSE, file, FALSE),
          "host tensor dump writes all float bytes");
    rewind(file);
    CHECK(nvinfer_engine_tensor_file_io(restored, sizeof restored, FALSE, file, TRUE),
          "host tensor overwrite reads all float bytes");
    CHECK(memcmp(source, restored, sizeof source) == 0, "tensor overwrite preserves binary data");
    CHECK(!nvinfer_engine_tensor_file_io(restored, sizeof restored, FALSE, file, TRUE),
          "exhausted tensor source fails instead of applying partial data");
    CHECK(memcmp(source, restored, sizeof source) == 0, "failed overwrite leaves tensor unchanged");
    fclose(file);
}

/* A2 class filters and class-attrs bounds apply after clustering in frame
 * coordinates, and filter-out-class-ids also exists as a GObject property. */
static void test_detection_filter_config(void)
{
    char dir[] = "/tmp/nvinfer-detect-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp detection filter");
    gchar *path = g_build_filename(dir, "pgie.txt", NULL);
    const char *body = "[property]\nfilter-out-class-ids=1;3\n"
                       "[class-attrs-all]\npost-cluster-threshold=0.6\n"
                       "detected-min-w=20\ndetected-min-h=10\n"
                       "detected-max-w=200\ndetected-max-h=100\n";
    CHECK(g_file_set_contents(path, body, -1, NULL), "write detection filter config");
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    GError *err = NULL;
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "parse detection filter config");
    CHECK(!nvinfer_cfg_keep_detection(&cfg, 1, 0.9f, 30, 30), "filtered class rejected");
    CHECK(!nvinfer_cfg_keep_detection(&cfg, 0, 0.5f, 30, 30), "post threshold rejects");
    CHECK(!nvinfer_cfg_keep_detection(&cfg, 0, 0.9f, 19, 30), "minimum width rejects");
    CHECK(!nvinfer_cfg_keep_detection(&cfg, 0, 0.9f, 30, 101), "maximum height rejects");
    CHECK(nvinfer_cfg_keep_detection(&cfg, 0, 0.6f, 20, 100), "bounds are inclusive");
    g_clear_error(&err);
    nvinfer_cfg_clear(&cfg);
    GstElement *e = make_inf();
    if (e) {
        g_object_set(e, "config-file-path", path, NULL);
        gchar *ids = NULL;
        g_object_get(e, "filter-out-class-ids", &ids, NULL);
        CHECK(ids && strcmp(ids, "1:3") == 0, "factory exposes config filter ids");
        g_free(ids);
        gst_object_unref(e);
    }
    unlink(path);
    rmdir(dir);
    g_free(path);
}

/* A2 fixture 139: class-attrs-all supplies defaults and class-attrs-0
 * overrides only the keys it names, regardless of group order. */
static void test_class_attrs_override(void)
{
    char dir[] = "/tmp/nvinfer-attrs-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp class attrs");
    gchar *path = g_build_filename(dir, "pgie.yml", NULL);
    const char *body = "class-attrs-0:\n"
                       "  pre-cluster-threshold: 0.4\n"
                       "  detected-min-w: 20\n"
                       "  border-color: 1;0;0;1\n"
                       "  topk: 5\n"
                       "  nms-iou-threshold: 0.7\n"
                       "class-attrs-all:\n"
                       "  pre-cluster-threshold: 0.25\n"
                       "  post-cluster-threshold: 0.2\n"
                       "  detected-min-w: 8\n"
                       "  bg-color: 0;1;0;0.5\n"
                       "property:\n"
                       "  num-detected-classes: 2\n";
    CHECK(g_file_set_contents(path, body, -1, NULL), "write class attrs YAML");
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    GError *err = NULL;
    CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "parse class attrs YAML");
    CHECK(nvinfer_cfg_precluster_for_class(&cfg, 0) > 0.39f, "class 0 precluster override");
    CHECK(nvinfer_cfg_precluster_for_class(&cfg, 1) > 0.24f &&
              nvinfer_cfg_precluster_for_class(&cfg, 1) < 0.26f,
          "class 1 inherits all precluster");
    CHECK(!nvinfer_cfg_keep_detection(&cfg, 0, 0.3f, 15, 20), "class 0 minimum width override");
    CHECK(nvinfer_cfg_keep_detection(&cfg, 1, 0.3f, 15, 20), "class 1 inherits all minimum width");
    CHECK(cfg.class_attrs[0].mask & NVINFER_CLASS_BORDER, "class border parsed");
    CHECK(cfg.class_attrs[0].topk == 5 && cfg.class_attrs[0].nms_iou > 0.69f,
          "class clustering overrides parsed");
    CHECK(cfg.has_bg_color && cfg.bg_rgba[1] == 1.f, "all background color parsed");
    g_clear_error(&err);
    nvinfer_cfg_clear(&cfg);
    unlink(path);
    rmdir(dir);
    g_free(path);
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

static void test_dummy_passthrough(void)
{
    GError *err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=4 pattern=ball ! "
                         "video/x-raw,format=NV12,width=160,height=120,framerate=30/1 ! "
                         "nvinfer name=pgie ! fakesink sync=false",
                         &err);
    CHECK(pipe != NULL, "parse dummy nvinfer");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    wait_eos(pipe, "dummy nvinfer EOS", 15 * GST_SECOND);
    gst_object_unref(pipe);
}

/* process-mode=2 without a model must still PLAYING → EOS (cpu-ci dummy). */
static void test_dummy_secondary_eos(void)
{
    GError *err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=4 pattern=ball ! "
                         "video/x-raw,format=NV12,width=160,height=120,framerate=30/1 ! "
                         "nvinfer name=sgie process-mode=2 unique-id=2 infer-on-gie-id=1 ! "
                         "fakesink sync=false",
                         &err);
    CHECK(pipe != NULL, "parse dummy secondary nvinfer");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    wait_eos(pipe, "dummy secondary nvinfer EOS", 15 * GST_SECOND);
    gst_object_unref(pipe);
}

/* Config keys from nvinfer-config-keys.txt for the secondary/ROI path. */
static void test_secondary_config_keys(void)
{
    char dir[] = "/tmp/nvinfer-sgie-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp sgie");
    char path[256];
    snprintf(path, sizeof path, "%s/sgie.txt", dir);
    FILE *f = fopen(path, "w");
    CHECK(f != NULL, "write sgie cfg");
    if (!f)
        return;
    fprintf(f, "[property]\n"
               "process-mode=2\n"
               "network-type=1\n"
               "operate-on-gie-id=1\n"
               "operate-on-class-ids=0;2\n"
               "input-object-min-width=16\n"
               "input-object-min-height=16\n"
               "input-object-max-width=640\n"
               "input-object-max-height=640\n"
               "classifier-threshold=0.51\n"
               "infer-dims=3;224;224\n"
               "gie-unique-id=2\n"
               "batch-size=1\n");
    fclose(f);

    GstElement *e = make_inf();
    if (!e)
        return;
    g_object_set(e, "config-file-path", path, NULL);
    gint pmode = 0, gie = 0;
    guint uid = 0;
    gchar *ids = NULL;
    g_object_get(e, "process-mode", &pmode, "infer-on-gie-id", &gie, "unique-id", &uid,
                 "infer-on-class-ids", &ids, NULL);
    CHECK(pmode == 2, "config process-mode=2 (secondary)");
    CHECK(gie == 1, "config operate-on-gie-id → infer-on-gie-id");
    CHECK(uid == 2, "config gie-unique-id");
    CHECK(ids && strstr(ids, "0") && strstr(ids, "2"), "config operate-on-class-ids");
    g_free(ids);
    gst_object_unref(e);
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
    CHECK(!needed_has(buf, "libmigraphx_c"), "no linked libmigraphx_c (dlopen only)");
}

static void test_output_tensor_requires_model(void)
{
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(
        "videotestsrc num-buffers=1 ! video/x-raw,format=NV12,width=32,height=32 ! "
        "nvinfer output-tensor-meta=true ! fakesink sync=false",
        &err);
    CHECK(pipe != NULL && err == NULL, "tensor-meta model gate pipeline parses");
    g_clear_error(&err);
    if (!pipe)
        return;
    GstBus *bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR,
          "requested output tensor cannot silently use dummy backend");
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
}

static void test_host_output_float_conversion(void)
{
    int64_t shape[] = {3};
    uint16_t half[] = {0x3d00, 0xc000, 0x4300};
    int64_t int64_values[] = {8, 18, -2};
    uint8_t uint8_values[] = {0, 127, 255};
    ProviderTensor half_tensor = {
        .ptr = half, .shape = shape, .shape_len = 1, .data_type = NV_PROV_HALF};
    ProviderTensor int64_tensor = {
        .ptr = int64_values, .shape = shape, .shape_len = 1, .data_type = NV_PROV_INT64};
    ProviderTensor uint8_tensor = {
        .ptr = uint8_values, .shape = shape, .shape_len = 1, .data_type = NV_PROV_UINT8};
    size_t count = 0;
    void *hold = NULL;
    const float *values = nvinfer_host_output_floats(&half_tensor, &count, &hold);
    CHECK(values && count == 3 && hold, "host FP16 detector output is converted");
    if (values) {
        CHECK(values[0] == 1.25f && values[1] == -2.f && values[2] == 3.5f,
              "FP16 values preserve their numeric values");
    }
    g_free(hold);
    hold = NULL;
    values = nvinfer_host_output_floats(&int64_tensor, &count, &hold);
    CHECK(values && count == 3 && hold, "host INT64 output is converted");
    if (values)
        CHECK(values[0] == 8.f && values[1] == 18.f && values[2] == -2.f, "INT64 values");
    g_free(hold);
    hold = NULL;
    values = nvinfer_host_output_floats(&uint8_tensor, &count, &hold);
    CHECK(values && count == 3 && hold, "host UINT8 output is converted");
    if (values)
        CHECK(values[0] == 0.f && values[1] == 127.f && values[2] == 255.f, "UINT8 values");
    g_free(hold);
}

static void test_resnet_tensor_channel_offset(void)
{
    int64_t batch16_shape[] = {16, 1, 30, 40};
    int64_t batch1_shape[] = {1, 1, 30, 40};
    int64_t squeezed_shape[] = {1, 30, 40};
    ProviderTensor batch16 = {.shape = batch16_shape, .shape_len = 4};
    ProviderTensor batch1 = {.shape = batch1_shape, .shape_len = 4};
    ProviderTensor squeezed = {.shape = squeezed_shape, .shape_len = 3};

    CHECK(nvinfer_resnet_channel_offset(&batch16) == 1,
          "rank-4 batch-16 outputs skip the batch dimension");
    CHECK(nvinfer_resnet_channel_offset(&batch1) == 1,
          "rank-4 batch-1 outputs skip the batch dimension");
    CHECK(nvinfer_resnet_channel_offset(&squeezed) == 0,
          "rank-3 outputs start at the channel dimension");
}

static void test_extra_properties_and_class_attrs(void)
{
    GstElement *e = make_inf();
    CHECK(e != NULL, "make nvinfer for extra props");
    if (e) {
        gboolean out_mask = FALSE, clip_roi = FALSE, crop_roi = FALSE, strong = FALSE;
        gchar *dyn = NULL;
        g_object_set(e, "output-instance-mask", TRUE, "clip-object-outside-roi", FALSE,
                     "crop-objects-to-roi-boundary", TRUE, "strongly-typed", TRUE,
                     "dynamic-properties", "batch-size=2", NULL);
        g_object_get(e, "output-instance-mask", &out_mask, "clip-object-outside-roi", &clip_roi,
                     "crop-objects-to-roi-boundary", &crop_roi, "strongly-typed", &strong,
                     "dynamic-properties", &dyn, NULL);
        CHECK(out_mask == TRUE, "output-instance-mask roundtrip");
        CHECK(clip_roi == FALSE, "clip-object-outside-roi roundtrip");
        CHECK(crop_roi == TRUE, "crop-objects-to-roi-boundary roundtrip");
        CHECK(strong == TRUE, "strongly-typed roundtrip");
        CHECK(g_strcmp0(dyn, "batch-size=2") == 0, "dynamic-properties roundtrip");
        g_free(dyn);
        gst_object_unref(e);
    }

    /* Full class-attrs-N key coverage: post-cluster-threshold, detected-max-w/h, bg-color,
     * eps, dbscan-min-score, group-threshold, plus rejection of unknown class-attrs keys. */
    char path[] = "/tmp/nvinfer-class-attrs-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "mkstemp class-attrs");
    if (fd >= 0) {
        const char *body = "[property]\n"
                           "gpu-id=0\n"
                           "num-detected-classes=4\n"
                           "[class-attrs-0]\n"
                           "post-cluster-threshold=0.45\n"
                           "detected-max-w=320\n"
                           "detected-max-h=240\n"
                           "bg-color=0.1;0.2;0.3;0.4\n"
                           "eps=0.35\n"
                           "dbscan-min-score=0.25\n"
                           "group-threshold=2\n";
        (void)write(fd, body, strlen(body));
        close(fd);
        NvInferCfg cfg;
        GError *err = NULL;
        nvinfer_cfg_init(&cfg);
        CHECK(nvinfer_cfg_parse_ini(&cfg, path, &err), "load class-attrs-0 extended keys");
        g_clear_error(&err);
        CHECK(cfg.class_attrs[0].mask & NVINFER_CLASS_POSTCLUSTER, "post-cluster-threshold set");
        CHECK(cfg.class_attrs[0].max_width == 320 && cfg.class_attrs[0].max_height == 240,
              "detected-max-w/h set");
        CHECK(cfg.class_attrs[0].mask & NVINFER_CLASS_BG, "bg-color set");
        CHECK(cfg.class_attrs[0].group_threshold == 2, "group-threshold set");
        nvinfer_cfg_clear(&cfg);
        unlink(path);
    }

    char bad_path[] = "/tmp/nvinfer-class-attrs-bad-XXXXXX";
    fd = mkstemp(bad_path);
    if (fd >= 0) {
        const char *body = "[property]\n"
                           "gpu-id=0\n"
                           "[class-attrs-0]\n"
                           "not-a-real-class-key=1\n";
        (void)write(fd, body, strlen(body));
        close(fd);
        NvInferCfg cfg;
        GError *err = NULL;
        nvinfer_cfg_init(&cfg);
        CHECK(!nvinfer_cfg_parse_ini(&cfg, bad_path, &err),
              "unknown class-attrs key fails cfg load");
        g_clear_error(&err);
        nvinfer_cfg_clear(&cfg);
        unlink(bad_path);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvinfer_register(NULL), "register");
    test_factory_name();
    test_md_property_names_present();
    test_property_defaults();
    test_property_roundtrip();
    test_extra_properties_and_class_attrs();
    test_caps_templates();
    test_config_known_keys();
    test_input_tensor_meta_survives_omitted_key();
    test_config_reload_and_invalid_numbers();
    test_yaml_config_and_atomic_reload();
    test_unsupported_config_key_gate();
    test_secondary_controls();
    test_config_enum_and_class_filter_validation();
    test_output_blob_selection();
    test_host_output_float_conversion();
    test_resnet_tensor_channel_offset();
    test_tensor_file_config();
    test_tensor_file_binary_io();
    test_detection_filter_config();
    test_class_attrs_override();
    test_secondary_config_keys();
    test_dummy_passthrough();
    test_dummy_secondary_eos();
    test_output_tensor_requires_model();
    test_no_closed_link_edges(argv[0]);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinfer: all checks passed\n");
    return 0;
}
