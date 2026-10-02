/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdspreprocess (packet nvds-pre-postprocess / #191).
 *
 * Derived BEFORE implementation from:
 *   includes/nvdspreprocess_meta.h (GstNvDsPreProcessBatchMeta /
 *     NvDsPreProcessTensorMeta, attached as NVDS_PREPROCESS_BATCH_META)
 *   includes/nvdsmeta.h (NVDS_PREPROCESS_BATCH_META)
 *   DS 9.1 gst-nvdspreprocess GObject table (unique-id, enable, gpu-id,
 *     process-on-frame, operate-on-gie-id, target-unique-ids, config-file)
 *   config_preprocess.txt keys (process-on-roi, roi-params-src-*,
 *     network-input-shape, tensor-name)
 *
 * GPU path: SKIP without HIP. Else PLAYING→EOS and the probe buffer carries
 * a prepared CxHxW float tensor in NvDsPreProcessTensorMeta.
 */
#include <gst/gst.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "gstnvdspreprocess.h"
#include "nvdsmeta.h"
#include "nvdspreprocess_meta.h"
#include "preprocess_cfg.h"
#include "preprocess_tensor.h"
#include "preprocess_hip.h"

#ifndef PREPROCESS_FIXTURE_DIR
#define PREPROCESS_FIXTURE_DIR "."
#endif
#ifndef MUX_PLUGIN_PATH
#define MUX_PLUGIN_PATH ""
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static float tensor_float_at(const NvDsPreProcessTensorMeta *tm, size_t index);

static GstElement *make_pre(void)
{
    GstElement *e = gst_element_factory_make("nvdspreprocess", NULL);
    CHECK(e != NULL, "nvdspreprocess factory");
    return e;
}

/* DS 9.1 GObject properties (open gstnvdspreprocess.cpp). */
static const char *k_md_props[] = {
    "unique-id",         "enable",      "gpu-id", "process-on-frame", "operate-on-gie-id",
    "target-unique-ids", "config-file",
};

static void test_factory_name(void)
{
    GstElement *e = make_pre();
    if (e)
        gst_object_unref(e);
}

static void test_md_property_names_present(void)
{
    GstElement *e = make_pre();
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
    GstElement *e = make_pre();
    if (!e)
        return;
    guint uid = 0, gpu = 99;
    gboolean enable = FALSE, pof = FALSE;
    gint gie = 0;
    gchar *cfg = (gchar *)"x", *ids = (gchar *)"x";
    g_object_get(e, "unique-id", &uid, "enable", &enable, "gpu-id", &gpu, "process-on-frame", &pof,
                 "operate-on-gie-id", &gie, "config-file", &cfg, "target-unique-ids", &ids, NULL);
    CHECK(uid == 15, "unique-id default 15");
    CHECK(enable == TRUE, "enable default true");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(pof == TRUE, "process-on-frame default true");
    CHECK(gie == -1, "operate-on-gie-id default -1");
    CHECK(cfg && cfg[0] == 0, "config-file default empty");
    CHECK(ids && ids[0] == 0, "target-unique-ids default empty");
    g_free(cfg);
    g_free(ids);
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_pre();
    if (!e)
        return;
    guint uid = 0, gpu = 0;
    gboolean enable = TRUE, pof = TRUE;
    gint gie = 0;
    gchar *ids = NULL, *cfg = NULL;
    g_object_set(e, "unique-id", 9, "enable", FALSE, "gpu-id", 1, "process-on-frame", FALSE,
                 "operate-on-gie-id", 3, "target-unique-ids", "1;2", "config-file", "/tmp/x.txt",
                 NULL);
    g_object_get(e, "unique-id", &uid, "enable", &enable, "gpu-id", &gpu, "process-on-frame", &pof,
                 "operate-on-gie-id", &gie, "target-unique-ids", &ids, "config-file", &cfg, NULL);
    CHECK(uid == 9, "unique-id roundtrip");
    CHECK(enable == FALSE, "enable roundtrip");
    CHECK(gpu == 1, "gpu-id roundtrip");
    CHECK(pof == FALSE, "process-on-frame roundtrip");
    CHECK(gie == 3, "operate-on-gie-id roundtrip");
    CHECK(ids && strcmp(ids, "1;2") == 0, "target-unique-ids roundtrip");
    CHECK(cfg && strstr(cfg, "x.txt"), "config-file roundtrip");
    g_free(ids);
    g_free(cfg);
    gst_object_unref(e);
}

static void test_caps_templates(void)
{
    GstElement *e = make_pre();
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

static void test_config_ini_known_keys(void)
{
    GstElement *e = make_pre();
    if (!e)
        return;
    char path[512];
    snprintf(path, sizeof path, "%s/config_preprocess.txt", PREPROCESS_FIXTURE_DIR);
    g_object_set(e, "config-file", path, NULL);
    guint uid = 0;
    gchar *name = NULL, *got = NULL, *ids = NULL;
    g_object_get(e, "unique-id", &uid, "config-file", &got, "target-unique-ids", &ids, NULL);
    CHECK(uid == 5, "unique-id from config");
    CHECK(got && strstr(got, "config_preprocess.txt"), "config-file stored");
    CHECK(ids && strstr(ids, "1"), "target-unique-ids from config");
    g_free(got);
    g_free(ids);
    /* tensor-name is config-only; exposed via attached meta in the pipeline test. */
    g_free(name);
    gst_object_unref(e);
}

static void test_config_yaml_subset(void)
{
    GstElement *e = make_pre();
    if (!e)
        return;
    char path[512];
    snprintf(path, sizeof path, "%s/config_preprocess.yml", PREPROCESS_FIXTURE_DIR);
    g_object_set(e, "config-file", path, NULL);
    guint uid = 0;
    g_object_get(e, "unique-id", &uid, NULL);
    CHECK(uid == 7, "unique-id from yaml");
    gst_object_unref(e);
}

static void test_unsupported_custom_callback_rejected(void)
{
    char path[] = "/tmp/preprocess-custom-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "create custom callback fixture");
    if (fd < 0)
        return;
    FILE *out = fdopen(fd, "w");
    fputs("[property]\ncustom-lib-path=libcustom.so\n"
          "custom-tensor-preparation-function=PrepareTensor\n",
          out);
    fclose(out);
    NvDsPreprocessCfg cfg;
    CHECK(!nvdspreprocess_cfg_parse(&cfg, path), "CUDA custom callback rejects config");
    gchar *launch = g_strdup_printf("videotestsrc num-buffers=1 ! "
                                    "video/x-raw,format=RGBA,width=2,height=2,framerate=1/1 ! "
                                    "nvdspreprocess config-file=%s ! fakesink sync=false",
                                    path);
    GError *error = NULL;
    GstElement *pipe = gst_parse_launch(launch, &error);
    CHECK(pipe != NULL, "parse rejected-custom pipeline");
    if (pipe) {
        GstBus *bus = gst_element_get_bus(pipe);
        gst_element_set_state(pipe, GST_STATE_PLAYING);
        GstMessage *msg = gst_bus_timed_pop_filtered(
            bus, 5 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR,
              "unsupported custom callback fails the pipeline");
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
            GError *pipeline_error = NULL;
            gchar *debug = NULL;
            gst_message_parse_error(msg, &pipeline_error, &debug);
            CHECK(pipeline_error &&
                      strstr(pipeline_error->message,
                             "custom tensor function must be CustomTensorPreparation"),
                  "unknown custom function is rejected by name");
            g_clear_error(&pipeline_error);
            g_free(debug);
        }
        if (msg)
            gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }
    g_clear_error(&error);
    g_free(launch);
    unlink(path);
}

static void test_sequence_tensor_config_accepted(void)
{
    char path[] = "/tmp/preprocess-sequence-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "create sequence config fixture");
    if (fd < 0)
        return;
    FILE *out = fdopen(fd, "w");
    fputs("[property]\n"
          "network-input-shape=4;3;32;224;224\n"
          "network-input-order=2\n"
          "network-color-format=0\n"
          "tensor-name=input_rgb\n"
          "target-unique-ids=1\n"
          "custom-lib-path=/opt/nvidia/deepstream/deepstream/lib/"
          "libnvds_custom_sequence_preprocess.so\n"
          "custom-tensor-preparation-function=CustomSequenceTensorPreparation\n"
          "[user-configs]\n"
          "channel-scale-factors=0.007843137;0.007843137;0.007843137\n"
          "channel-mean-offsets=127.5;127.5;127.5\n"
          "stride=1\n"
          "subsample=0\n"
          "[group-0]\n"
          "src-ids=0;1;2;3\n"
          "process-on-roi=1\n"
          "roi-params-src-0=0;0;1280;720\n",
          out);
    fclose(out);
    NvDsPreprocessCfg cfg;
    CHECK(nvdspreprocess_cfg_parse(&cfg, path), "sequence preprocess config parses");
    CHECK(cfg.sequence_custom, "CustomSequenceTensorPreparation is the sequence path");
    CHECK(cfg.network_input_shape.size() == 5 && cfg.network_input_shape[2] == 32 &&
              cfg.network_input_shape[3] == 224 && cfg.network_input_shape[4] == 224,
          "sequence shape is N,C,S,H,W");
    CHECK(cfg.processing_width == 224 && cfg.processing_height == 224,
          "sequence spatial size comes from the last two dims");
    CHECK(cfg.user_configs.size() == 4, "user-configs reach the custom library");
    CHECK(!cfg.unsupported_custom_callback, "sequence function is not the CUDA ABI rejection");
    unlink(path);

    char bad[] = "/tmp/preprocess-rank5-XXXXXX";
    fd = mkstemp(bad);
    CHECK(fd >= 0, "create bare rank-5 fixture");
    if (fd < 0)
        return;
    out = fdopen(fd, "w");
    fputs("[property]\nnetwork-input-shape=4;3;32;224;224\nnetwork-input-order=2\n", out);
    fclose(out);
    NvDsPreprocessCfg rejected;
    CHECK(!nvdspreprocess_cfg_parse(&rejected, bad), "rank-5 without the sequence function rejects");
    unlink(bad);
}

static void test_invalid_tensor_shape_rejected(void)
{
    char path[] = "/tmp/preprocess-shape-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "create invalid shape fixture");
    if (fd < 0)
        return;
    FILE *out = fdopen(fd, "w");
    fputs("[property]\nnetwork-input-shape=1;3;0;8\n", out);
    fclose(out);
    NvDsPreprocessCfg cfg;
    CHECK(!nvdspreprocess_cfg_parse(&cfg, path), "zero tensor dimension rejects config");
    unlink(path);
}

static void test_missing_config_reports_underlying_error(void)
{
    char path[256];
    snprintf(path, sizeof path, "/tmp/nvdspreprocess-missing-%ld.txt", (long)getpid());
    unlink(path);
    NvDsPreprocessCfg cfg;
    CHECK(!nvdspreprocess_cfg_parse(&cfg, path) &&
              cfg.error_reason.find("No such file or directory") != std::string::npos,
          "INI loader preserves underlying missing-file error");
    gchar *launch = g_strdup_printf("videotestsrc num-buffers=1 ! "
                                    "video/x-raw,format=RGBA,width=2,height=2,framerate=1/1 ! "
                                    "nvdspreprocess config-file=%s ! fakesink sync=false",
                                    path);
    GError *error = NULL;
    GstElement *pipe = gst_parse_launch(launch, &error);
    CHECK(pipe != NULL, "parse missing-config pipeline");
    if (pipe) {
        GstBus *bus = gst_element_get_bus(pipe);
        gst_element_set_state(pipe, GST_STATE_PLAYING);
        GstMessage *msg = gst_bus_timed_pop_filtered(
            bus, 5 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        GError *pipeline_error = NULL;
        gchar *debug = NULL;
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR)
            gst_message_parse_error(msg, &pipeline_error, &debug);
        CHECK(pipeline_error && strstr(pipeline_error->message, "No such file or directory"),
              "set_caps exposes exact INI loader failure");
        g_clear_error(&pipeline_error);
        g_free(debug);
        if (msg)
            gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }
    g_clear_error(&error);
    g_free(launch);
}

static void check_unreadable_or_malformed_ini(const char *path, const char *tag)
{
    GKeyFile *key = g_key_file_new();
    GError *underlying = NULL;
    CHECK(!g_key_file_load_from_file(key, path, G_KEY_FILE_NONE, &underlying) && underlying,
          "fixture has an underlying GLib INI error");
    if (!underlying) {
        g_key_file_free(key);
        return;
    }
    NvDsPreprocessCfg cfg;
    CHECK(!nvdspreprocess_cfg_parse(&cfg, path) && cfg.error_reason == underlying->message, tag);
    gchar *launch = g_strdup_printf("videotestsrc num-buffers=1 ! "
                                    "video/x-raw,format=RGBA,width=2,height=2,framerate=1/1 ! "
                                    "nvdspreprocess config-file=%s ! fakesink sync=false",
                                    path);
    GError *parse_error = NULL;
    GstElement *pipe = gst_parse_launch(launch, &parse_error);
    CHECK(pipe != NULL, "parse invalid INI pipeline");
    if (pipe) {
        GstBus *bus = gst_element_get_bus(pipe);
        gst_element_set_state(pipe, GST_STATE_PLAYING);
        GstMessage *msg = gst_bus_timed_pop_filtered(
            bus, 5 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
        GError *pipeline_error = NULL;
        gchar *debug = NULL;
        if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR)
            gst_message_parse_error(msg, &pipeline_error, &debug);
        gchar *expected = g_strdup_printf("nvdspreprocess config invalid: %s", underlying->message);
        CHECK(pipeline_error && strcmp(pipeline_error->message, expected) == 0,
              "set_caps preserves exact underlying GLib INI diagnostic");
        g_free(expected);
        g_clear_error(&pipeline_error);
        g_free(debug);
        if (msg)
            gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }
    g_clear_error(&parse_error);
    g_free(launch);
    g_clear_error(&underlying);
    g_key_file_free(key);
}

static void test_unreadable_and_malformed_ini_diagnostics(void)
{
    char dir[] = "/tmp/nvdspreprocess-unreadable-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "make unreadable INI path");
    check_unreadable_or_malformed_ini(dir, "directory INI preserves exact read error");
    rmdir(dir);
    char path[] = "/tmp/nvdspreprocess-malformed-XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0, "make malformed INI file");
    if (fd >= 0) {
        FILE *out = fdopen(fd, "w");
        fputs("[property]\nthis line has no equals sign\n", out);
        fclose(out);
        check_unreadable_or_malformed_ini(path, "malformed INI preserves exact parse error");
        unlink(path);
    }
}

static void wait_eos(GstElement *pipe, const char *tag, GstClockTime to)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, tag);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, to, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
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
    int saw_tensor;
    int shape_ok;
    int name_ok;
    int size_ok;
    int roi_ok;
} ProbeAcc;

static GstPadProbeReturn tensor_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    ProbeAcc *acc = (ProbeAcc *)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (GList *l = batch->batch_user_meta_list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        if (!um || um->base_meta.meta_type != NVDS_PREPROCESS_BATCH_META)
            continue;
        GstNvDsPreProcessBatchMeta *pm = (GstNvDsPreProcessBatchMeta *)um->user_meta_data;
        if (!pm || !pm->tensor_meta)
            continue;
        acc->saw_tensor = 1;
        NvDsPreProcessTensorMeta *tm = pm->tensor_meta;
        if (tm->raw_tensor_buffer && tm->tensor_shape.size() == 4 && tm->tensor_shape[0] >= 1 &&
            tm->tensor_shape[1] == 3 && tm->tensor_shape[2] == 32 && tm->tensor_shape[3] == 32)
            acc->shape_ok = 1;
        if (tm->tensor_name == "input_1")
            acc->name_ok = 1;
        guint64 expect = 1ull * 3ull * 32ull * 32ull * sizeof(float);
        if (tm->buffer_size >= expect && tm->data_type == NvDsDataType_FP32)
            acc->size_ok = 1;
        if (!pm->roi_vector.empty())
            acc->roi_ok = 1;
    }
    return GST_PAD_PROBE_OK;
}

static void test_pipeline_tensor_meta(int require_hip)
{
    if (require_hip && !nvdspreprocess_hip_available()) {
        printf("SKIP no HIP\n");
        return;
    }
    if (require_hip)
        nvdspreprocess_hip_reset_hits();

    char path[512];
    snprintf(path, sizeof path, "%s/config_preprocess.txt", PREPROCESS_FIXTURE_DIR);
    char launch[1024];
    snprintf(launch, sizeof launch,
             "videotestsrc num-buffers=4 pattern=ball ! "
             "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
             "nvdspreprocess name=pre config-file=%s ! fakesink name=sink sync=false",
             path);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "parse nvdspreprocess");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    GstElement *pre = gst_bin_get_by_name(GST_BIN(pipe), "pre");
    CHECK(pre != NULL, "named preprocess");
    GstPad *src = pre ? gst_element_get_static_pad(pre, "src") : NULL;
    ProbeAcc acc;
    memset(&acc, 0, sizeof acc);
    if (src)
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, tensor_probe, &acc, NULL);
    wait_eos(pipe, require_hip ? "preprocess gpu EOS" : "preprocess EOS", 20 * GST_SECOND);
    CHECK(acc.saw_tensor, "NVDS_PREPROCESS_BATCH_META tensor attached");
    CHECK(acc.shape_ok, "tensor_shape NCHW 1;3;32;32");
    CHECK(acc.name_ok, "tensor_name input_1");
    CHECK(acc.size_ok, "buffer_size CxHxW float");
    CHECK(acc.roi_ok, "roi_vector non-empty");
    if (require_hip)
        CHECK(nvdspreprocess_hip_hits() > 0, "HIP ROI tensor path used");
    if (src)
        gst_object_unref(src);
    if (pre)
        gst_object_unref(pre);
    gst_object_unref(pipe);
}

static void test_dummy_passthrough_eos(void)
{
    GError *err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=4 pattern=ball ! "
                         "video/x-raw,format=RGBA,width=64,height=64,framerate=30/1 ! "
                         "nvdspreprocess name=pre enable=true ! fakesink sync=false",
                         &err);
    CHECK(pipe != NULL, "parse dummy preprocess");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    wait_eos(pipe, "dummy preprocess EOS", 15 * GST_SECOND);
    gst_object_unref(pipe);
}

static NvDsObjectMeta *add_object(NvDsBatchMeta *batch, NvDsFrameMeta *frame, int gie, int class_id,
                                  float x, float y, float w, float h)
{
    NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
    obj->unique_component_id = gie;
    obj->class_id = class_id;
    obj->rect_params.left = x;
    obj->rect_params.top = y;
    obj->rect_params.width = w;
    obj->rect_params.height = h;
    nvds_add_obj_meta_to_frame(frame, obj, NULL);
    return obj;
}

static void test_sgie_object_contract(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/config_sgie.txt", PREPROCESS_FIXTURE_DIR);
    NvDsPreprocessCfg cfg;
    CHECK(nvdspreprocess_cfg_parse(&cfg, path), "SGIE config parses");
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 8, 8);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, 0x40, info.size);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map SGIE frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_id = 7;
    nvds_add_frame_meta_to_batch(batch, frame);
    add_object(batch, frame, 3, 2, 1, 1, 3, 3); /* wrong GIE */
    add_object(batch, frame, 4, 1, 1, 1, 3, 3); /* wrong class */
    add_object(batch, frame, 4, 2, 1, 1, 1, 3); /* below min width */
    add_object(batch, frame, 4, 2, 1, 1, 7, 3); /* above max width */
    NvDsObjectMeta *wanted = add_object(batch, frame, 4, 2, 2, 3, 3, 2);
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id), "SGIE tensor prepared");
    CHECK(g_list_length(batch->batch_user_meta_list) == 1, "one SGIE tensor meta");
    if (batch->batch_user_meta_list) {
        auto *um = (NvDsUserMeta *)batch->batch_user_meta_list->data;
        auto *pm = (GstNvDsPreProcessBatchMeta *)um->user_meta_data;
        CHECK(pm->roi_vector.size() == 1, "only matching object selected");
        if (pm->roi_vector.size() == 1) {
            CHECK(pm->roi_vector[0].object_meta == wanted, "ROI retains object identity");
            CHECK(pm->roi_vector[0].frame_meta == frame, "ROI retains frame identity");
            CHECK(pm->roi_vector[0].roi.left == 2 && pm->roi_vector[0].roi.top == 3,
                  "ROI uses object bounds");
        }
        CHECK(pm->tensor_meta->tensor_shape[0] == 1, "shape counts selected objects");
    }
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_unmatched_source_has_no_tensor(void)
{
    NvDsPreprocessCfg cfg;
    NvDsPreprocessGroup group;
    group.name = "group-0";
    group.src_ids.push_back(3);
    cfg.groups.push_back(group);
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 4, 4);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map source frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_id = 7;
    nvds_add_frame_meta_to_batch(batch, frame);
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "unmatched source handled");
    CHECK(batch->batch_user_meta_list == NULL, "unmatched source has no tensor");
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_sgie_roi_overlap_without_pgie_flag(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/config_sgie_roi.txt", PREPROCESS_FIXTURE_DIR);
    NvDsPreprocessCfg cfg;
    CHECK(nvdspreprocess_cfg_parse(&cfg, path), "SGIE ROI sample config parses");
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 8, 8);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map SGIE ROI frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_id = 7;
    nvds_add_frame_meta_to_batch(batch, frame);
    add_object(batch, frame, 4, 2, 5, 2, 2, 2); /* wholly outside */
    NvDsObjectMeta *edge = add_object(batch, frame, 4, 2, 3, 2, 2, 2);
    NvDsObjectMeta *inside = add_object(batch, frame, 4, 2, 2, 2, 1, 1);
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "SGIE ROI overlap tensor prepared");
    auto *pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
                   ->user_meta_data;
    CHECK(pm->roi_vector.size() == 2, "outside object excluded; edge overlap retained");
    if (pm->roi_vector.size() == 2)
        CHECK(pm->roi_vector[0].object_meta == edge && pm->roi_vector[1].object_meta == inside,
              "SGIE ROI preserves edge and inside object order");
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_wildcard_source_reuses_roi_zero(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 4, 4};
    NvDsPreprocessGroup group;
    group.name = "group-0";
    group.src_ids.push_back(-1);
    group.process_on_roi = TRUE;
    group.rois.emplace_back(0, std::vector<NvDsPreprocessRoi>{{1, 2, 3, 4}});
    cfg.groups.push_back(group);
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 8, 8);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map wildcard frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_id = 7;
    nvds_add_frame_meta_to_batch(batch, frame);
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "wildcard source tensor prepared");
    CHECK(batch->batch_user_meta_list != NULL, "wildcard source has tensor");
    if (batch->batch_user_meta_list) {
        auto *pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
                       ->user_meta_data;
        CHECK(pm->roi_vector.size() == 1 && pm->roi_vector[0].roi.left == 1 &&
                  pm->roi_vector[0].roi.top == 2,
              "source 7 uses source 0 wildcard ROI");
    }
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_roi_batch_split(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {2, 3, 4, 4};
    NvDsPreprocessGroup group;
    group.name = "group-0";
    group.process_on_roi = TRUE;
    std::vector<NvDsPreprocessRoi> boxes = {{0, 0, 2, 2}, {2, 0, 2, 2}, {4, 0, 2, 2}};
    group.rois.emplace_back(0, boxes);
    cfg.groups.push_back(group);
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 8, 8);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map split frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_id = 0;
    nvds_add_frame_meta_to_batch(batch, frame);
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "split ROI tensors prepared");
    CHECK(g_list_length(batch->batch_user_meta_list) == 2, "three ROIs form two tensor batches");
    if (g_list_length(batch->batch_user_meta_list) == 2) {
        auto *a = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
                      ->user_meta_data;
        auto *b =
            (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->next->data)
                ->user_meta_data;
        CHECK(a->roi_vector.size() == 2 && b->roi_vector.size() == 1,
              "ROI order and batch cardinality retained");
        CHECK(a->tensor_meta->tensor_shape[0] == 2 && b->tensor_meta->tensor_shape[0] == 1,
              "tensor shape reflects each batch");
        CHECK(a->tensor_meta->meta_id != b->tensor_meta->meta_id,
              "each tensor meta has a distinct ID");
    }
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_tensor_meta_copy_keeps_values(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 4, 4};
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 4, 4);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, 0x40, info.size);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map copied frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    guint meta_id = 0;
    nvdspreprocess_hip_reset_hits();
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "tensor for copy prepared");
    NvDsBatchMeta *copy = (NvDsBatchMeta *)nvds_batch_meta_copy_func(batch, NULL);
    auto *orig_pm =
        (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
            ->user_meta_data;
    auto *copy_pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)copy->batch_user_meta_list->data)
                        ->user_meta_data;
    float original[48] = {}, copied[48] = {};
    if (nvdspreprocess_hip_hits() > 0) {
        CHECK(nvdspreprocess_hip_copy_to_host(original, orig_pm->tensor_meta->raw_tensor_buffer,
                                              sizeof original) == 0,
              "read original HIP tensor");
        CHECK(nvdspreprocess_hip_copy_to_host(copied, copy_pm->tensor_meta->raw_tensor_buffer,
                                              sizeof copied) == 0,
              "read copied HIP tensor");
    }
    else {
        memcpy(original, orig_pm->tensor_meta->raw_tensor_buffer, sizeof original);
        memcpy(copied, copy_pm->tensor_meta->raw_tensor_buffer, sizeof copied);
    }
    CHECK(original[0] != 0.f, "source tensor has pixel values");
    CHECK(memcmp(original, copied, sizeof original) == 0, "copy retains tensor values");
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(copy);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_copied_sgie_roi_survives_source_release(void)
{
    NvDsPreprocessCfg cfg;
    cfg.process_on_frame = FALSE;
    cfg.operate_on_gie_id = 4;
    cfg.network_input_shape = {1, 3, 2, 2};
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 4, 4);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map copied SGIE frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    frame->source_id = 7;
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsObjectMeta *obj = add_object(batch, frame, 4, 2, 1, 1, 2, 2);
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "copied SGIE tensor prepared");
    NvDsBatchMeta *copy = (NvDsBatchMeta *)nvds_batch_meta_copy_func(batch, NULL);
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
    auto *pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)copy->batch_user_meta_list->data)
                   ->user_meta_data;
    CHECK(pm->roi_vector.size() == 1, "copied ROI retained");
    if (pm->roi_vector.size() == 1) {
        const NvDsRoiMeta &roi = pm->roi_vector[0];
        CHECK(roi.frame_meta && roi.frame_meta != frame && roi.frame_meta->source_id == 7,
              "copied ROI owns its frame identity");
        CHECK(roi.object_meta && roi.object_meta != obj && roi.object_meta->class_id == 2 &&
                  roi.object_meta->rect_params.left == 1,
              "copied ROI owns its object identity");
    }
    nvds_destroy_batch_meta(copy);
}

static void test_normalization_and_letterbox(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 2, 2};
    cfg.pixel_norm = 0.5f;
    cfg.offsets[0] = 10.f;
    cfg.maintain_aspect_ratio = TRUE;
    cfg.symmetric_padding = TRUE;
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 4, 2);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, 100, info.size);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map letterbox frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    guint meta_id = 0;
    nvdspreprocess_hip_reset_hits();
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "letterbox tensor prepared");
    auto *pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
                   ->user_meta_data;
    float pixels[12] = {};
    if (nvdspreprocess_hip_hits() > 0)
        CHECK(nvdspreprocess_hip_copy_to_host(pixels, pm->tensor_meta->raw_tensor_buffer,
                                              sizeof pixels) == 0,
              "read letterbox HIP tensor");
    else
        memcpy(pixels, pm->tensor_meta->raw_tensor_buffer, sizeof pixels);
    CHECK(pixels[0] == 0.f, "symmetric letterbox pads top row");
    CHECK(pixels[2] == 45.f, "offset is normalized with pixel values");
    CHECK(pm->roi_vector[0].scale_ratio_x == 0.5 && pm->roi_vector[0].scale_ratio_y == 0.5 &&
              pm->roi_vector[0].offset_left == 0 && pm->roi_vector[0].offset_top == 0.5,
          "symmetric letterbox publishes uniform scale and centered pad");
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_asymmetric_letterbox_metadata(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 2, 2};
    cfg.maintain_aspect_ratio = TRUE;
    cfg.symmetric_padding = FALSE;
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 4, 2);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, 100, info.size);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map asymmetric frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    guint meta_id = 0;
    nvdspreprocess_hip_reset_hits();
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "asymmetric letterbox tensor prepared");
    auto *pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
                   ->user_meta_data;
    float first = tensor_float_at(pm->tensor_meta, 0);
    CHECK(first == 100.f, "asymmetric letterbox starts pixels at top");
    CHECK(pm->roi_vector[0].scale_ratio_x == 0.5 && pm->roi_vector[0].scale_ratio_y == 0.5 &&
              pm->roi_vector[0].offset_left == 0 && pm->roi_vector[0].offset_top == 0,
          "asymmetric letterbox publishes top-left placement");
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_tensor_data_types(void)
{
    for (int dtype : {1, 2, 3, 4, 5, 6, 7}) {
        NvDsPreprocessCfg cfg;
        cfg.network_input_shape = {1, 3, 1, 1};
        cfg.tensor_data_type = dtype;
        cfg.pixel_norm = 1.505f;
        cfg.offsets[0] = 200.f;
        GstVideoInfo info;
        gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 1, 1);
        GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
        gst_buffer_memset(buf, 0, 100, info.size);
        GstVideoFrame vf;
        CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map typed frame");
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        nvds_add_frame_meta_to_batch(batch, frame);
        guint meta_id = 0;
        nvdspreprocess_hip_reset_hits();
        CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
              "typed tensor prepared");
        auto *pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
                       ->user_meta_data;
        size_t element_size = dtype == 1 || dtype == 2   ? 1
                              : dtype == 7               ? 2
                              : dtype == 5 || dtype == 6 ? 8
                                                         : 4;
        CHECK(pm->tensor_meta->data_type == (NvDsDataType)dtype, "tensor datatype matches config");
        CHECK(pm->tensor_meta->buffer_size == 3 * element_size,
              "typed buffer has correct byte size");
        unsigned char pixels[24] = {};
        if (nvdspreprocess_hip_hits() > 0)
            CHECK(nvdspreprocess_hip_copy_to_host(pixels, pm->tensor_meta->raw_tensor_buffer,
                                                  pm->tensor_meta->buffer_size) == 0,
                  "read typed HIP tensor");
        else
            memcpy(pixels, pm->tensor_meta->raw_tensor_buffer, pm->tensor_meta->buffer_size);
        if (dtype == 1)
            CHECK(pixels[0] == 0 && pixels[1] == 150, "UINT8 clamps negative and truncates");
        if (dtype == 2)
            CHECK((int8_t)pixels[0] == -128 && (int8_t)pixels[1] == 127,
                  "INT8 saturates both ends");
        if (dtype == 7) {
            _Float16 value;
            memcpy(&value, pixels, sizeof value);
            CHECK((float)value < -150.f && (float)value > -151.f, "FP16 pixel value");
        }
        gst_video_frame_unmap(&vf);
        nvds_destroy_batch_meta(batch);
        gst_buffer_unref(buf);
    }
}

static void test_nhwc_three_dimensional_shape(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_order = 1;
    cfg.network_input_shape = {1, 2, 3};
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 2, 1);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READWRITE), "map NHWC frame");
    guint8 *pixels = (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&vf, 0);
    pixels[0] = 255;
    pixels[1] = 0;
    pixels[2] = 0;
    pixels[3] = 255;
    pixels[4] = 0;
    pixels[5] = 0;
    pixels[6] = 255;
    pixels[7] = 255;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    guint meta_id = 0;
    nvdspreprocess_hip_reset_hits();
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "three-dimensional NHWC tensor prepared");
    if (batch->batch_user_meta_list) {
        auto *pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
                       ->user_meta_data;
        CHECK(pm->tensor_meta->tensor_shape == std::vector<int>({1, 1, 2, 3}),
              "NHWC shape preserves channel position");
        float values[6] = {};
        if (nvdspreprocess_hip_hits() > 0)
            CHECK(nvdspreprocess_hip_copy_to_host(values, pm->tensor_meta->raw_tensor_buffer,
                                                  sizeof values) == 0,
                  "read NHWC HIP tensor");
        else
            memcpy(values, pm->tensor_meta->raw_tensor_buffer, sizeof values);
        CHECK(values[0] == 255.f && values[1] == 0.f && values[2] == 0.f && values[3] == 0.f &&
                  values[4] == 0.f && values[5] == 255.f,
              "NHWC pixels retain channel interleave");
    }
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_fractional_roi_transform_matches_pixels(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 4, 4};
    cfg.maintain_aspect_ratio = TRUE;
    cfg.symmetric_padding = TRUE;
    NvDsPreprocessGroup group;
    group.process_on_roi = TRUE;
    group.rois.push_back({0, {{0.5f, 0.5f, 2.5f, 1.5f}}});
    cfg.groups.push_back(group);
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 4, 4);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, 100, info.size);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map fractional ROI frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    guint meta_id = 0;
    nvdspreprocess_hip_reset_hits();
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "fractional ROI tensor prepared");
    if (batch->batch_user_meta_list) {
        auto *pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
                       ->user_meta_data;
        const auto &roi = pm->roi_vector[0];
        CHECK(roi.roi.left == 0.f && roi.roi.top == 0.f && roi.roi.width == 2.f &&
                  roi.roi.height == 1.f && roi.scale_ratio_x == 2.0 && roi.scale_ratio_y == 2.0 &&
                  roi.offset_left == 0.0 && roi.offset_top == 1.0,
              "fractional ROI metadata uses sampled integer rectangle");
        float values[16] = {};
        if (nvdspreprocess_hip_hits() > 0)
            CHECK(nvdspreprocess_hip_copy_to_host(values, pm->tensor_meta->raw_tensor_buffer,
                                                  sizeof values) == 0,
                  "read fractional HIP tensor");
        else
            memcpy(values, pm->tensor_meta->raw_tensor_buffer, sizeof values);
        CHECK(values[0] == 0.f && values[4] == 100.f,
              "sampled pixels follow published letterbox padding");
    }
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_tensor_indexing_overflow_rejected(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 1, INT_MAX};
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 1, 1);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map overflow frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    guint meta_id = 0;
    CHECK(!nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "indexing-overflow shape rejected before allocation");
    CHECK(batch->batch_user_meta_list == NULL, "overflow leaves no partial metadata");
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_source_stride_product_overflow_rejected(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 1, 1};
    GstBuffer *buf = gst_buffer_new();
    GstVideoFrame fake = {};
    gst_video_info_set_format(&fake.info, GST_VIDEO_FORMAT_RGBA, 1, 2);
    fake.info.stride[0] = INT_MAX;
    fake.data[0] = (gpointer) "tiny";
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    guint meta_id = 0;
    CHECK(!nvdspreprocess_attach_tensor(buf, batch, &fake, &cfg, 0, &meta_id),
          "source stride product overflow rejected before copy/allocation");
    CHECK(batch->batch_user_meta_list == NULL, "overflow source leaves no metadata");
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_roi_gather_aligned_pitch_guard(void)
{
    CHECK(nvdspreprocess_roi_gather_safe_extents(1, 33554431, 1, 1),
          "largest safe aligned source extent is accepted");
    CHECK(!nvdspreprocess_roi_gather_safe_extents(1, 33554434, 1, 1),
          "aligned source pitch overflow rejected before allocation");
    CHECK(!nvdspreprocess_roi_gather_safe_extents(1, 1, 1, 33554434),
          "aligned destination pitch overflow rejected before allocation");
}

static void test_later_chunk_failure_rolls_back_metadata(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 2, 2};
    cfg.test_fail_after_chunks = 1;
    NvDsPreprocessGroup group;
    group.process_on_roi = TRUE;
    group.rois.push_back({0, {{0.f, 0.f, 2.f, 2.f}, {2.f, 0.f, 2.f, 2.f}}});
    cfg.groups.push_back(group);
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 4, 4);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, 80, info.size);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map rollback frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    guint meta_id = 9;
    CHECK(!nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id),
          "later chunk failure injected");
    CHECK(batch->batch_user_meta_list == NULL && meta_id == 9,
          "failed tensor batch publishes no partial metadata or ID");
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

typedef struct {
    int saw_batch;
    int saw_two_sources;
    int saw_distinct_pixels;
} BatchProbe;

static float tensor_float_at(const NvDsPreProcessTensorMeta *tm, size_t index)
{
    float value = 0.f;
    const float *ptr = (const float *)tm->raw_tensor_buffer + index;
    if (nvdspreprocess_hip_hits() > 0)
        CHECK(nvdspreprocess_hip_copy_to_host(&value, ptr, sizeof value) == 0,
              "read mux HIP tensor pixel");
    else
        memcpy(&value, ptr, sizeof value);
    return value;
}

static GstPadProbeReturn batch_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    BatchProbe *acc = (BatchProbe *)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    if (!batch || !batch->batch_user_meta_list)
        return GST_PAD_PROBE_OK;
    auto *um = (NvDsUserMeta *)batch->batch_user_meta_list->data;
    auto *pm = (GstNvDsPreProcessBatchMeta *)um->user_meta_data;
    if (!pm || !pm->tensor_meta)
        return GST_PAD_PROBE_OK;
    acc->saw_batch = 1;
    if (pm->roi_vector.size() == 2 && pm->roi_vector[0].frame_meta &&
        pm->roi_vector[1].frame_meta &&
        pm->roi_vector[0].frame_meta->source_id != pm->roi_vector[1].frame_meta->source_id)
        acc->saw_two_sources = 1;
    auto *tm = pm->tensor_meta;
    if (tm->tensor_shape.size() == 4 && tm->tensor_shape[0] == 2 && tm->tensor_shape[1] == 3) {
        size_t pixels = (size_t)tm->tensor_shape[2] * tm->tensor_shape[3];
        float first_r = tensor_float_at(tm, 0);
        float first_b = tensor_float_at(tm, 2 * pixels);
        float second_r = tensor_float_at(tm, 3 * pixels);
        float second_b = tensor_float_at(tm, 5 * pixels);
        guint first_source = pm->roi_vector[0].frame_meta->source_id;
        guint second_source = pm->roi_vector[1].frame_meta->source_id;
        acc->saw_distinct_pixels =
            (first_source == 0 && second_source == 1 && first_r > first_b && second_b > second_r) ||
            (first_source == 1 && second_source == 0 && first_b > first_r && second_r > second_b);
    }
    return GST_PAD_PROBE_OK;
}

static void test_mux_batch_sources(void)
{
    GError *err = NULL;
    GstPlugin *mux = gst_plugin_load_file(MUX_PLUGIN_PATH, &err);
    CHECK(mux != NULL, "load nvstreammux plugin");
    if (!mux) {
        g_clear_error(&err);
        return;
    }
    gst_object_unref(mux);
    GstElement *pipe = gst_parse_launch(
        "nvstreammux name=m batch-size=2 width=4 height=4 batched-push-timeout=1000000 ! "
        "nvdspreprocess name=pre ! fakesink sync=false "
        "videotestsrc num-buffers=1 pattern=red ! "
        "video/x-raw,format=RGBA,width=4,height=4,framerate=1/1 ! m.sink_0 "
        "videotestsrc num-buffers=1 pattern=blue ! "
        "video/x-raw,format=RGBA,width=4,height=4,framerate=1/1 ! m.sink_1",
        &err);
    CHECK(pipe != NULL, "parse two-source preprocess pipeline");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    GstElement *pre = gst_bin_get_by_name(GST_BIN(pipe), "pre");
    GstPad *src = gst_element_get_static_pad(pre, "src");
    BatchProbe acc = {};
    nvdspreprocess_hip_reset_hits();
    gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, batch_probe, &acc, NULL);
    wait_eos(pipe, "two-source preprocess EOS", 15 * GST_SECOND);
    CHECK(acc.saw_batch, "preprocess attaches batch tensor");
    CHECK(acc.saw_two_sources, "tensor ROIs refer to both mux sources");
    CHECK(acc.saw_distinct_pixels, "tensor samples contain each source's pixels");
    gst_object_unref(src);
    gst_object_unref(pre);
    gst_object_unref(pipe);
}

static GstPadProbeReturn later_source_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    int *matched = (int *)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    if (!batch || !batch->batch_user_meta_list)
        return GST_PAD_PROBE_OK;
    auto *pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
                   ->user_meta_data;
    if (pm && pm->roi_vector.size() == 1 && pm->roi_vector[0].frame_meta &&
        pm->roi_vector[0].frame_meta->source_id == 1 &&
        tensor_float_at(pm->tensor_meta, 2 * 4 * 4) > tensor_float_at(pm->tensor_meta, 0))
        *matched = 1;
    return GST_PAD_PROBE_OK;
}

static void test_later_mux_source_matches(void)
{
    char path[512];
    snprintf(path, sizeof path, "%s/config_source_one.txt", PREPROCESS_FIXTURE_DIR);
    char launch[1500];
    snprintf(launch, sizeof launch,
             "nvstreammux name=m batch-size=2 width=4 height=4 batched-push-timeout=1000000 ! "
             "nvdspreprocess name=pre config-file=%s ! fakesink sync=false "
             "videotestsrc num-buffers=1 pattern=red ! "
             "video/x-raw,format=RGBA,width=4,height=4,framerate=1/1 ! m.sink_0 "
             "videotestsrc num-buffers=1 pattern=blue ! "
             "video/x-raw,format=RGBA,width=4,height=4,framerate=1/1 ! m.sink_1",
             path);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(launch, &err);
    CHECK(pipe != NULL, "parse later-source pipeline");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    GstElement *pre = gst_bin_get_by_name(GST_BIN(pipe), "pre");
    GstPad *src = gst_element_get_static_pad(pre, "src");
    int matched = 0;
    nvdspreprocess_hip_reset_hits();
    gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, later_source_probe, &matched, NULL);
    wait_eos(pipe, "later-source preprocess EOS", 15 * GST_SECOND);
    CHECK(matched, "later source selected with its own pixel data");
    gst_object_unref(src);
    gst_object_unref(pre);
    gst_object_unref(pipe);
}

static void destroy_test_surface(gpointer data)
{
    NvBufSurfaceDestroy((NvBufSurface *)data);
}

static void test_device_only_surface(void)
{
    if (!nvdspreprocess_hip_available())
        return;
    NvBufSurfaceCreateParams params = {};
    params.width = 2;
    params.height = 2;
    params.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_CUDA_DEVICE;
    params.isContiguous = true;
    NvBufSurface *surface = NULL;
    CHECK(NvBufSurfaceCreate(&surface, 1, &params) == 0, "create device preprocess surface");
    if (!surface)
        return;
    surface->numFilled = 1;
    NvBufSurfaceParams *sp = &surface->surfaceList[0];
    std::vector<uint8_t> source(sp->dataSize, 0);
    for (int y = 0; y < 2; y++) {
        for (int x = 0; x < 2; x++) {
            size_t at = (size_t)y * sp->planeParams.pitch[0] + (size_t)x * 4;
            source[at] = 20;
            source[at + 1] = 40;
            source[at + 2] = 60;
            source[at + 3] = 255;
        }
    }
    CHECK(nvdspreprocess_hip_copy_to_device(sp->dataPtr, source.data(), source.size()) == 0,
          "upload device preprocess pixels");
    GstBuffer *buf = gst_buffer_new();
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              surface, destroy_test_surface);
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 2, 2};
    guint meta_id = 0;
    nvdspreprocess_hip_reset_hits();
    CHECK(nvdspreprocess_attach_tensor(buf, batch, NULL, &cfg, 0, &meta_id),
          "device-only tensor prepared without host frame");
    CHECK(nvdspreprocess_hip_hits() > 0, "device-only surface uses HIP ROI kernel");
    if (batch->batch_user_meta_list) {
        auto *pm = (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
                       ->user_meta_data;
        CHECK(tensor_float_at(pm->tensor_meta, 0) == 20.f &&
                  tensor_float_at(pm->tensor_meta, 4) == 40.f &&
                  tensor_float_at(pm->tensor_meta, 8) == 60.f,
              "device-only source channels preserved");
    }
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_invalid_gpu_id_rejected(void)
{
    if (!nvdspreprocess_hip_available())
        return;
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 1, 1};
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 1, 1);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READ), "map invalid GPU frame");
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    guint meta_id = 0;
    CHECK(!nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, G_MAXUINT, &meta_id),
          "invalid gpu-id rejects tensor preparation");
    CHECK(batch->batch_user_meta_list == NULL, "invalid GPU emits no tensor");
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdspreprocess_register(NULL), "register");
    int gpu_only = argc > 1 && strcmp(argv[1], "gpu") == 0;
    if (gpu_only) {
        test_pipeline_tensor_meta(1);
        test_invalid_gpu_id_rejected();
        test_device_only_surface();
        if (g_fail) {
            fprintf(stderr, "%d checks failed\n", g_fail);
            return 1;
        }
        printf("nvdspreprocess gpu: all checks passed\n");
        return 0;
    }
    test_factory_name();
    test_md_property_names_present();
    test_property_defaults();
    test_property_roundtrip();
    test_caps_templates();
    test_config_ini_known_keys();
    test_config_yaml_subset();
    test_unsupported_custom_callback_rejected();
    test_sequence_tensor_config_accepted();
    test_invalid_tensor_shape_rejected();
    test_missing_config_reports_underlying_error();
    test_unreadable_and_malformed_ini_diagnostics();
    test_dummy_passthrough_eos();
    test_pipeline_tensor_meta(0);
    test_sgie_object_contract();
    test_unmatched_source_has_no_tensor();
    test_sgie_roi_overlap_without_pgie_flag();
    test_wildcard_source_reuses_roi_zero();
    test_roi_batch_split();
    test_tensor_meta_copy_keeps_values();
    test_copied_sgie_roi_survives_source_release();
    test_normalization_and_letterbox();
    test_asymmetric_letterbox_metadata();
    test_tensor_data_types();
    test_nhwc_three_dimensional_shape();
    test_fractional_roi_transform_matches_pixels();
    test_tensor_indexing_overflow_rejected();
    test_source_stride_product_overflow_rejected();
    test_roi_gather_aligned_pitch_guard();
    test_later_chunk_failure_rolls_back_metadata();
    test_mux_batch_sources();
    test_later_mux_source_matches();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdspreprocess: all checks passed\n");
    return 0;
}
