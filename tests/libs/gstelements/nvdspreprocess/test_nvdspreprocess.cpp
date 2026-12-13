/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvdspreprocess (packet nvds-pre-postprocess).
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
#include <gst/base/gstbasetransform.h>
#include <dlfcn.h>
#include <gst/gst.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "gstnvdsmeta.h"
#include "gstnvdspreprocess.h"
#include "nvdsmeta.h"
#include "nvdspreprocess_meta.h"
#include "custom_preprocess.h"
#include "nvbufsurface.h"
#include "nvds_roi_gather.h"
#include "preprocess_cfg.h"
#include "preprocess_tensor.h"
#include "preprocess_hip.h"
#include "preprocess_sequence.h"

#ifndef PREPROCESS_FIXTURE_DIR
#define PREPROCESS_FIXTURE_DIR "."
#endif
#ifndef MUX_PLUGIN_PATH
#define MUX_PLUGIN_PATH ""
#endif
#ifndef PREPROCESS_PLUGIN_PATH
#define PREPROCESS_PLUGIN_PATH ""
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
    CHECK(!nvdspreprocess_cfg_parse(&rejected, bad),
          "rank-5 without the sequence function rejects");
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

/* ---- Config-file contract: DS Gst-nvdspreprocess [property], [user-configs],
 * [group-N] keys, open custom-lib ABI, and sequence (3D) configuration. ---- */

static std::string write_temp_config(const char *suffix, const char *content)
{
    std::string templ = std::string("/tmp/nvdspreprocess-cfg-XXXXXX") + suffix;
    std::vector<char> path(templ.begin(), templ.end());
    path.push_back('\0');
    int fd = mkstemps(path.data(), (int)strlen(suffix));
    CHECK(fd >= 0, "create temporary config");
    if (fd < 0)
        return std::string();
    FILE *out = fdopen(fd, "w");
    fputs(content, out);
    fclose(out);
    return std::string(path.data());
}

static void test_config_ini_full_key_set(void)
{
    std::string path = write_temp_config(".txt", "[property]\n"
                                                 "enable=0\n"
                                                 "unique-id=21\n"
                                                 "gpu-id=0\n"
                                                 "process-on-frame=0\n"
                                                 "operate-on-gie-id=3\n"
                                                 "target-unique-ids=4;5;6\n"
                                                 "maintain-aspect-ratio=1\n"
                                                 "symmetric-padding=1\n"
                                                 "network-input-order=1\n"
                                                 "network-input-shape=2;24;40;3\n"
                                                 "network-color-format=1\n"
                                                 "tensor-data-type=5\n"
                                                 "tensor-name=nhwc_in\n"
                                                 "offsets=1.5;2.5;3.5\n"
                                                 "scaling-filter=1\n"
                                                 "tensor-buf-pool-size=4\n"
                                                 "[user-configs]\n"
                                                 "custom-key=hello\n"
                                                 "pixel-normalization-factor=0.25\n"
                                                 "[group-0]\n"
                                                 "src-ids=1;2\n"
                                                 "operate-on-class-ids=0;2\n"
                                                 "input-object-min-width=8\n"
                                                 "input-object-min-height=9\n"
                                                 "input-object-max-width=100\n"
                                                 "input-object-max-height=110\n"
                                                 "process-on-all-objects=0\n"
                                                 "roi-params-src-1=0;0;10;10;5;5;20;20\n"
                                                 "draw-roi=1\n"
                                                 "[group-1]\n"
                                                 "src-ids=-1\n"
                                                 "process-on-roi=1\n");
    NvDsPreprocessCfg cfg;
    CHECK(nvdspreprocess_cfg_parse(&cfg, path.c_str()), "full DS key set parses");
    CHECK(cfg.enable == FALSE, "enable=0 disables");
    CHECK(cfg.unique_id == 21, "unique-id");
    CHECK(cfg.process_on_frame == FALSE, "process-on-frame=0 selects object mode");
    CHECK(cfg.operate_on_gie_id == 3, "operate-on-gie-id");
    CHECK(cfg.target_unique_ids == std::vector<guint64>({4, 5, 6}),
          "target-unique-ids is a semicolon list");
    CHECK(cfg.maintain_aspect_ratio && cfg.symmetric_padding, "aspect and padding flags");
    CHECK(cfg.network_input_order == 1, "network-input-order=1 is NHWC");
    CHECK(cfg.network_input_shape == std::vector<int>({2, 24, 40, 3}), "NHWC shape list");
    CHECK(cfg.network_color_format == 1, "network-color-format=1 is BGR");
    CHECK(cfg.tensor_data_type == 5, "tensor-data-type");
    CHECK(cfg.tensor_name == "nhwc_in", "tensor-name");
    CHECK(cfg.offsets[0] == 1.5f && cfg.offsets[1] == 2.5f && cfg.offsets[2] == 3.5f,
          "offsets are per-channel");
    CHECK(cfg.pixel_norm == 0.25f, "pixel-normalization-factor from [user-configs]");
    bool custom_key = false;
    for (const auto &kv : cfg.user_configs)
        custom_key |= kv.first == "custom-key" && kv.second == "hello";
    CHECK(custom_key, "free-form [user-configs] keys are kept for the custom library");
    CHECK(cfg.groups.size() == 2, "two [group-N] sections");
    if (cfg.groups.size() == 2) {
        const NvDsPreprocessGroup &g = cfg.groups[0];
        CHECK(g.src_ids == std::vector<int>({1, 2}), "group src-ids");
        CHECK(g.operate_on_class_ids == std::vector<int>({0, 2}), "operate-on-class-ids");
        CHECK(g.input_object_min_width == 8 && g.input_object_min_height == 9 &&
                  g.input_object_max_width == 100 && g.input_object_max_height == 110,
              "input-object min/max bounds");
        CHECK(g.process_on_all_objects == FALSE, "process-on-all-objects=0");
        CHECK(g.rois.size() == 1 && g.rois[0].first == 1 && g.rois[0].second.size() == 2,
              "roi-params-src-1 holds two left;top;width;height boxes");
        if (g.rois.size() == 1 && g.rois[0].second.size() == 2)
            CHECK(g.rois[0].second[1].left == 5 && g.rois[0].second[1].top == 5 &&
                      g.rois[0].second[1].width == 20 && g.rois[0].second[1].height == 20,
                  "second ROI box");
        CHECK(cfg.groups[1].src_ids == std::vector<int>({-1}) && cfg.groups[1].process_on_roi,
              "src-ids=-1 wildcard group");
    }
    unlink(path.c_str());
}

static void expect_config_rejected(const char *content, const char *tag)
{
    std::string path = write_temp_config(".txt", content);
    NvDsPreprocessCfg cfg;
    CHECK(!nvdspreprocess_cfg_parse(&cfg, path.c_str()) && !cfg.error_reason.empty(), tag);
    unlink(path.c_str());
}

static void test_config_out_of_range_rejected(void)
{
    NvDsPreprocessCfg cfg;
    CHECK(!nvdspreprocess_cfg_parse(&cfg, NULL), "NULL config path rejected");
    CHECK(!nvdspreprocess_cfg_parse(&cfg, ""), "empty config path rejected");
    expect_config_rejected("[property]\nnetwork-input-order=2\nnetwork-input-shape=1;3;4;4\n",
                           "NCDHW order without a sequence library rejected");
    expect_config_rejected("[property]\nnetwork-color-format=3\n",
                           "color format outside RGB/BGR/GRAY rejected");
    expect_config_rejected("[property]\ntensor-data-type=8\n", "unknown NvDsDataType rejected");
    expect_config_rejected("[property]\nnetwork-input-shape=3;4\n", "rank-2 tensor shape rejected");
    expect_config_rejected("[property]\nnetwork-input-shape=1;3;4;4\n"
                           "custom-tensor-preparation-function=CustomTensorPreparation\n",
                           "tensor preparation function without custom-lib-path rejected");
    expect_config_rejected("[property]\nnetwork-input-shape=1;3;4;4\n"
                           "custom-lib-path=" CUSTOM2D_LIB "\n"
                           "custom-tensor-preparation-function=CustomTensorPreparation\n"
                           "[group-0]\ncustom-input-transformation-function=SomethingElse\n",
                           "unknown input transformation function rejected");
    expect_config_rejected("[property]\nnetwork-input-shape=1;3;4;4\n"
                           "custom-lib-path=/nonexistent-dir/libnot-there.so\n"
                           "custom-tensor-preparation-function=CustomTensorPreparation\n",
                           "missing custom library rejected");
    expect_config_rejected("[property]\nnetwork-input-shape=1;3;32;4;4\n"
                           "custom-lib-path=/nonexistent-dir/libseq.so\n"
                           "custom-tensor-preparation-function=CustomSequenceTensorPreparation\n"
                           "network-input-order=2\n"
                           "[group-0]\ncustom-input-transformation-function=X\n",
                           "sequence library with a transform function is the CUDA ABI");
    expect_config_rejected("[property]\nnetwork-input-shape=1;3;4;4\n"
                           "custom-lib-path=/nonexistent-dir/libseq.so\n"
                           "custom-tensor-preparation-function=CustomSequenceTensorPreparation\n",
                           "sequence library requires a five-dimension shape");
    expect_config_rejected("[property]\nnetwork-input-shape=1;3;4;4\n"
                           "[group-0]\ncustom-input-transformation-function="
                           "CustomAsyncTransformation\n",
                           "input transformation function without a library is the CUDA ABI");
}

static void test_config_yaml_syntax(void)
{
    std::string path = write_temp_config(".yaml", "%YAML 1.2\n"
                                                  "# DS preprocess YAML\n"
                                                  "property:\n"
                                                  "  tensor-name: \"quoted name\"\n"
                                                  "  unique-id: 9 # trailing comment \t\r\n"
                                                  "  a line without a key separator\n"
                                                  "  target-unique-ids: 3;4\n"
                                                  "\n"
                                                  "group-0:\n"
                                                  "  src-ids: 0\n"
                                                  "  process-on-roi: 1\n"
                                                  "  roi-params-src-0: 1;2;3;4\n");
    NvDsPreprocessCfg cfg;
    CHECK(nvdspreprocess_cfg_parse(&cfg, path.c_str()), ".yaml extension is YAML");
    CHECK(cfg.tensor_name == "quoted name", "YAML double-quoted scalar");
    CHECK(cfg.unique_id == 9, "YAML trailing comment ignored");
    CHECK(cfg.target_unique_ids == std::vector<guint64>({3, 4}), "YAML list value");
    CHECK(cfg.groups.size() == 1 && cfg.groups[0].rois.size() == 1 &&
              cfg.groups[0].rois[0].second.size() == 1 &&
              cfg.groups[0].rois[0].second[0].left == 1 &&
              cfg.groups[0].rois[0].second[0].height == 4,
          "YAML group ROI");
    unlink(path.c_str());
    std::string missing = path + "-missing.yml";
    CHECK(!nvdspreprocess_cfg_parse(&cfg, missing.c_str()) &&
              cfg.error_reason.find("cannot open") != std::string::npos,
          "missing YAML config reports why");
}

static std::string dir_of(const char *file)
{
    std::string s(file);
    return s.substr(0, s.rfind('/'));
}

static void test_custom_lib_path_resolution(void)
{
    /* Relative custom-lib-path resolves next to the config file. */
    char dir[] = "/tmp/nvdspreprocess-rel-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "make relative-lib dir");
    std::string link = std::string(dir) + "/libmine.so";
    CHECK(symlink(CUSTOM2D_LIB, link.c_str()) == 0, "place relative custom lib");
    std::string cfg_path = std::string(dir) + "/config.txt";
    FILE *out = fopen(cfg_path.c_str(), "w");
    fputs("[property]\nnetwork-input-shape=1;3;4;4\ncustom-lib-path=libmine.so\n"
          "custom-tensor-preparation-function=CustomTensorPreparation\n",
          out);
    fclose(out);
    NvDsPreprocessCfg cfg;
    CHECK(nvdspreprocess_cfg_parse(&cfg, cfg_path.c_str()) && cfg.custom_lib_path == link,
          "relative custom-lib-path resolves against the config directory");
    unlink(cfg_path.c_str());
    unlink(link.c_str());
    rmdir(dir);

    /* Stock configs name NVIDIA's install path. Without it, the same basename
     * on GST_PLUGIN_PATH is used. */
    const char *stock =
        "/opt/nvidia/deepstream/deepstream/lib/gst-plugins/libcustom2d_preprocess.so";
    if (access(stock, R_OK) == 0)
        return;
    std::string conf = write_temp_config(
        ".txt", "[property]\nnetwork-input-shape=1;3;4;4\n"
                "custom-lib-path=/opt/nvidia/deepstream/deepstream/lib/gst-plugins/"
                "libcustom2d_preprocess.so\n"
                "custom-tensor-preparation-function=CustomTensorPreparation\n");
    gchar *saved = g_strdup(g_getenv("GST_PLUGIN_PATH"));
    std::string plugin_path = std::string(":/nonexistent-plugin-dir:") + dir_of(CUSTOM2D_LIB);
    g_setenv("GST_PLUGIN_PATH", plugin_path.c_str(), TRUE);
    NvDsPreprocessCfg stock_cfg;
    CHECK(nvdspreprocess_cfg_parse(&stock_cfg, conf.c_str()) &&
              stock_cfg.custom_lib_path == CUSTOM2D_LIB,
          "stock libcustom2d_preprocess.so found on GST_PLUGIN_PATH");
    g_setenv("GST_PLUGIN_PATH", "/nonexistent-plugin-dir", TRUE);
    NvDsPreprocessCfg absent_cfg;
    CHECK(!nvdspreprocess_cfg_parse(&absent_cfg, conf.c_str()) &&
              absent_cfg.error_reason.find("custom library missing") != std::string::npos,
          "stock library absent from GST_PLUGIN_PATH is reported missing");
    if (saved)
        g_setenv("GST_PLUGIN_PATH", saved, TRUE);
    else
        g_unsetenv("GST_PLUGIN_PATH");
    g_free(saved);
    unlink(conf.c_str());
}

static GstNvDsPreProcessBatchMeta *first_preprocess_meta(NvDsBatchMeta *batch)
{
    if (!batch || !batch->batch_user_meta_list)
        return NULL;
    return (GstNvDsPreProcessBatchMeta *)((NvDsUserMeta *)batch->batch_user_meta_list->data)
        ->user_meta_data;
}

/* One RGBA frame with every pixel set to (r, g, b, 255). */
struct RgbaFrame {
    GstVideoInfo info;
    GstBuffer *buf = nullptr;
    GstVideoFrame vf;
    NvDsBatchMeta *batch = nullptr;
    NvDsFrameMeta *frame = nullptr;

    RgbaFrame(int w, int h, guint8 r, guint8 g, guint8 b, bool with_frame_meta = true)
    {
        gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
        buf = gst_buffer_new_allocate(NULL, info.size, NULL);
        CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READWRITE), "map RGBA frame");
        for (int y = 0; y < h; y++) {
            guint8 *row = (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&vf, 0) +
                          (size_t)y * GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0);
            for (int x = 0; x < w; x++) {
                row[x * 4 + 0] = r;
                row[x * 4 + 1] = g;
                row[x * 4 + 2] = b;
                row[x * 4 + 3] = 255;
            }
        }
        batch = nvds_create_batch_meta(1);
        if (with_frame_meta) {
            frame = nvds_acquire_frame_meta_from_pool(batch);
            nvds_add_frame_meta_to_batch(batch, frame);
        }
    }
    ~RgbaFrame()
    {
        gst_video_frame_unmap(&vf);
        nvds_destroy_batch_meta(batch);
        gst_buffer_unref(buf);
    }
};

static void test_open_custom_lib_normalizes_and_fills_batch(void)
{
    std::string path = write_temp_config(".txt", "[property]\n"
                                                 "unique-id=6\n"
                                                 "target-unique-ids=1;2\n"
                                                 "network-input-shape=2;3;2;2\n"
                                                 "tensor-name=custom_in\n"
                                                 "custom-lib-path=" CUSTOM2D_LIB "\n"
                                                 "custom-tensor-preparation-function="
                                                 "CustomTensorPreparation\n"
                                                 "[user-configs]\n"
                                                 "pixel-normalization-factor=0.5\n"
                                                 "[group-0]\n"
                                                 "src-ids=0\n"
                                                 "custom-input-transformation-function="
                                                 "CustomAsyncTransformation\n"
                                                 "process-on-roi=0\n");
    NvDsPreprocessCfg cfg;
    CHECK(nvdspreprocess_cfg_parse(&cfg, path.c_str()), "open custom-lib config parses");
    std::string evidence = write_temp_config(".jsonl", "");
    g_setenv("MAINSTREAM_643_EVIDENCE", evidence.c_str(), TRUE);
    RgbaFrame f(2, 2, 100, 60, 20);
    f.frame->frame_num = 12;
    guint meta_id = 0;
    nvdspreprocess_hip_reset_hits();
    CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
          "custom-lib tensor prepared");
    g_unsetenv("MAINSTREAM_643_EVIDENCE");
    GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(f.batch);
    CHECK(pm != NULL, "custom-lib tensor attached");
    if (pm) {
        CHECK(pm->tensor_meta->tensor_shape == std::vector<int>({2, 3, 2, 2}),
              "network-input-shape batch is published even with one ROI");
        CHECK(pm->roi_vector.size() == 2, "ROI count matches the tensor batch");
        CHECK(pm->tensor_meta->tensor_name == "custom_in", "tensor-name");
        CHECK(pm->target_unique_ids == std::vector<guint64>({1, 2}), "target-unique-ids");
        bool ok = true;
        for (int n = 0; n < 2; n++) {
            for (int c = 0; c < 3; c++) {
                const float want = (c == 0 ? 100.f : c == 1 ? 60.f : 20.f) * 0.5f;
                for (int i = 0; i < 4; i++)
                    ok &= tensor_float_at(pm->tensor_meta, (size_t)((n * 3 + c) * 4 + i)) == want;
            }
        }
        CHECK(ok, "custom library applies pixel-normalization-factor to every batch slot");
    }
    gchar *lines = NULL;
    CHECK(g_file_get_contents(evidence.c_str(), &lines, NULL, NULL), "read evidence");
    CHECK(lines && strstr(lines, "\"kind\":\"prepared\"") && strstr(lines, "\"producer_id\":6") &&
              strstr(lines, "\"targets\":\"1;2\"") && strstr(lines, "\"shape\":\"2;3;2;2\"") &&
              strstr(lines, "\"tensor_name\":\"custom_in\"") && strstr(lines, "\"frame_num\":12"),
          "prepared tensor evidence names producer, targets, shape and frame");
    g_free(lines);

    /* Evidence is a no-op unless MAINSTREAM_643_EVIDENCE names a writable
     * file; the tensor is prepared either way. */
    gsize before = 0, after = 0;
    gchar *snapshot = NULL;
    g_file_get_contents(evidence.c_str(), &snapshot, &before, NULL);
    g_free(snapshot);
    g_setenv("MAINSTREAM_643_EVIDENCE", "/nonexistent-dir/evidence.jsonl", TRUE);
    RgbaFrame unwritable(2, 2, 1, 1, 1);
    CHECK(nvdspreprocess_attach_tensor(unwritable.buf, unwritable.batch, &unwritable.vf, &cfg, 0,
                                       &meta_id) &&
              unwritable.batch->batch_user_meta_list != NULL,
          "unwritable evidence path does not fail the tensor");
    g_unsetenv("MAINSTREAM_643_EVIDENCE");
    RgbaFrame unset(2, 2, 1, 1, 1);
    CHECK(nvdspreprocess_attach_tensor(unset.buf, unset.batch, &unset.vf, &cfg, 0, &meta_id) &&
              unset.batch->batch_user_meta_list != NULL,
          "custom-lib tensor without evidence prepared");
    g_file_get_contents(evidence.c_str(), &snapshot, &after, NULL);
    g_free(snapshot);
    CHECK(before == after, "no evidence written when MAINSTREAM_643_EVIDENCE is unset");
    unlink(evidence.c_str());
    unlink(path.c_str());

    /* A configured batch whose element count overflows is rejected. */
    NvDsPreprocessCfg huge;
    huge.network_input_shape = {INT_MAX, 3, INT_MAX, INT_MAX};
    huge.custom_lib_path = CUSTOM2D_LIB;
    huge.custom_tensor_function = "CustomTensorPreparation";
    RgbaFrame big(2, 2, 1, 1, 1);
    CHECK(!nvdspreprocess_attach_tensor(big.buf, big.batch, &big.vf, &huge, 0, &meta_id) &&
              big.batch->batch_user_meta_list == NULL,
          "overflowing configured tensor size rejected before allocation");
}

static void test_custom_lib_failures_reject_tensor(void)
{
    const char *libs[] = {FAIL_LIB_1, FAIL_LIB_2, FAIL_LIB_3, FAIL_LIB_4,
                          "/nonexistent-dir/libmissing.so"};
    const char *tags[] = {"library without CustomTensorPreparation fails the tensor",
                          "initLib returning NULL fails the tensor",
                          "CustomAsyncTransformation failure fails the tensor",
                          "CustomTensorPreparation failure fails the tensor",
                          "unloadable custom library fails the tensor"};
    for (size_t i = 0; i < G_N_ELEMENTS(libs); i++) {
        NvDsPreprocessCfg cfg;
        cfg.network_input_shape = {1, 3, 2, 2};
        cfg.custom_lib_path = libs[i];
        cfg.custom_tensor_function = "CustomTensorPreparation";
        RgbaFrame f(2, 2, 1, 2, 3);
        guint meta_id = 4;
        CHECK(!nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id), tags[i]);
        CHECK(f.batch->batch_user_meta_list == NULL && meta_id == 4,
              "failed custom preparation publishes no tensor");
    }
}

static void test_bgr_and_gray_color_formats(void)
{
    {
        NvDsPreprocessCfg cfg;
        cfg.network_input_shape = {1, 3, 1, 1};
        cfg.network_color_format = 1;
        RgbaFrame f(1, 1, 10, 20, 30);
        guint meta_id = 0;
        nvdspreprocess_hip_reset_hits();
        CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
              "BGR tensor prepared");
        GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(f.batch);
        if (pm)
            CHECK(tensor_float_at(pm->tensor_meta, 0) == 30.f &&
                      tensor_float_at(pm->tensor_meta, 1) == 20.f &&
                      tensor_float_at(pm->tensor_meta, 2) == 10.f,
                  "network-color-format=1 orders planes B,G,R");
    }
    {
        NvDsPreprocessCfg cfg;
        cfg.network_input_shape = {1, 1, 1, 1};
        cfg.network_color_format = 2;
        RgbaFrame f(1, 1, 10, 20, 30);
        guint meta_id = 0;
        nvdspreprocess_hip_reset_hits();
        CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
              "GRAY tensor prepared");
        GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(f.batch);
        if (pm) {
            CHECK(pm->tensor_meta->tensor_shape == std::vector<int>({1, 1, 1, 1}),
                  "GRAY tensor has one channel");
            /* BT.601 luma: 0.299 R + 0.587 G + 0.114 B = 18.15 */
            float v = tensor_float_at(pm->tensor_meta, 0);
            CHECK(v > 18.f && v < 18.3f, "network-color-format=2 is BT.601 luma");
        }
    }
    {
        NvDsPreprocessCfg cfg;
        cfg.network_input_shape = {1, 3, 1, 1};
        cfg.network_color_format = 2;
        RgbaFrame f(1, 1, 10, 20, 30);
        guint meta_id = 0;
        CHECK(!nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
              "GRAY with three channels in the shape is rejected");
    }
}

static void test_nv12_frame_converts_bt601(void)
{
    /* 2x2 NV12, Y=81 U=90 V=240: BT.601 limited-range red; blue falls below zero. */
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 2, 2);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame vf;
    CHECK(gst_video_frame_map(&vf, &info, buf, GST_MAP_READWRITE), "map NV12 frame");
    guint8 *y = (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&vf, 0);
    guint8 *uv = (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&vf, 1);
    int ys = GST_VIDEO_FRAME_PLANE_STRIDE(&vf, 0);
    y[0] = y[1] = y[ys] = y[ys + 1] = 81;
    uv[0] = 90;
    uv[1] = 240;
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 2, 2};
    cfg.maintain_aspect_ratio = TRUE;
    guint meta_id = 0;
    nvdspreprocess_hip_reset_hits();
    CHECK(nvdspreprocess_attach_tensor(buf, batch, &vf, &cfg, 0, &meta_id), "NV12 tensor prepared");
    GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(batch);
    if (pm) {
        float r = tensor_float_at(pm->tensor_meta, 0);
        float g = tensor_float_at(pm->tensor_meta, 4);
        float b = tensor_float_at(pm->tensor_meta, 8);
        CHECK(r == 255.f && g <= 2.f && b == 0.f, "NV12 BT.601 red clamps to the 0..255 range");
    }
    gst_video_frame_unmap(&vf);
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

/* An NvBufSurface on the buffer is the batched input (one surface per
 * frame batch_id), as nvstreammux provides it. */
static void test_nv12_system_surface_input(void)
{
    NvBufSurfaceCreateParams params = {};
    params.width = 2;
    params.height = 2;
    params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *surface = NULL;
    CHECK(NvBufSurfaceCreate(&surface, 1, &params) == 0, "create NV12 system surface");
    if (!surface)
        return;
    surface->numFilled = 1;
    CHECK(NvBufSurfaceMap(surface, 0, -1, NVBUF_MAP_WRITE) == 0, "map NV12 surface");
    NvBufSurfaceParams *sp = &surface->surfaceList[0];
    guint8 *y = (guint8 *)sp->mappedAddr.addr[0];
    guint8 *uv = (guint8 *)sp->mappedAddr.addr[1];
    if (y && uv) {
        const size_t ys = sp->planeParams.pitch[0];
        y[0] = y[1] = y[ys] = y[ys + 1] = 82;
        uv[0] = 90;
        uv[1] = 240;
    }
    NvBufSurfaceUnMap(surface, 0, -1);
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
          "NV12 surface tensor prepared without a mapped GstVideoFrame");
    GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(batch);
    if (pm)
        CHECK(tensor_float_at(pm->tensor_meta, 0) == 255.f &&
                  tensor_float_at(pm->tensor_meta, 4) <= 2.f &&
                  tensor_float_at(pm->tensor_meta, 8) <= 2.f,
              "NV12 surface pixels convert to RGB");
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_batch_without_frame_meta_uses_whole_frame(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 2, 2};
    RgbaFrame f(4, 2, 7, 7, 7, false);
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
          "frame-less batch tensor prepared");
    GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(f.batch);
    CHECK(pm && pm->roi_vector.size() == 1 && pm->roi_vector[0].frame_meta == NULL &&
              pm->roi_vector[0].roi.width == 4 && pm->roi_vector[0].roi.height == 2,
          "without frame meta the whole input frame is one ROI");

    /* Object mode needs frame metadata carrying objects. */
    NvDsPreprocessCfg objects;
    objects.process_on_frame = FALSE;
    objects.network_input_shape = {1, 3, 2, 2};
    RgbaFrame g(4, 2, 7, 7, 7, false);
    CHECK(nvdspreprocess_attach_tensor(g.buf, g.batch, &g.vf, &objects, 0, &meta_id) &&
              g.batch->batch_user_meta_list == NULL,
          "object mode without frame meta prepares nothing");

    /* Zero-area objects are not cropped. */
    RgbaFrame h(4, 2, 7, 7, 7);
    add_object(h.batch, h.frame, 1, 0, 1, 1, 0, 1);
    CHECK(nvdspreprocess_attach_tensor(h.buf, h.batch, &h.vf, &objects, 0, &meta_id) &&
              h.batch->batch_user_meta_list == NULL,
          "zero-width object is skipped");
}

static void test_attach_tensor_rejects_invalid_requests(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 1, 1};
    RgbaFrame f(1, 1, 1, 1, 1);
    guint meta_id = 0;
    CHECK(!nvdspreprocess_attach_tensor(NULL, f.batch, &f.vf, &cfg, 0, &meta_id), "NULL buffer");
    CHECK(!nvdspreprocess_attach_tensor(f.buf, NULL, &f.vf, &cfg, 0, &meta_id), "NULL batch");
    CHECK(!nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, NULL, 0, &meta_id), "NULL config");
    NvDsPreprocessCfg bad = cfg;
    bad.unsupported_custom_callback = TRUE;
    CHECK(!nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &bad, 0, &meta_id),
          "CUDA custom callback config rejected");
    bad = cfg;
    bad.network_input_order = 2;
    CHECK(!nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &bad, 0, &meta_id),
          "five-dimension order rejected on the 2D path");
    bad = cfg;
    bad.network_color_format = 3;
    CHECK(!nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &bad, 0, &meta_id),
          "unknown color format rejected");
    bad = cfg;
    bad.network_input_shape = {1, 3, 1, 1, 1};
    CHECK(!nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &bad, 0, &meta_id),
          "rank-5 shape rejected on the 2D path");
    bad = cfg;
    bad.network_input_shape = {1, 3, 0, 1};
    CHECK(!nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &bad, 0, &meta_id),
          "zero dimension rejected");
    bad = cfg;
    bad.tensor_data_type = 42;
    CHECK(!nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &bad, 0, &meta_id),
          "unknown data type rejected");
    CHECK(!nvdspreprocess_attach_tensor(f.buf, f.batch, NULL, &cfg, 0, &meta_id),
          "no mapped frame and no surface rejected");
    f.frame->batch_id = 3;
    CHECK(!nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
          "frame batch_id beyond the input batch rejected");
    CHECK(f.batch->batch_user_meta_list == NULL, "rejected requests attach nothing");
    CHECK(
        !nvdspreprocess_publish_device_tensor(NULL, NULL, 0, NULL, 0, &cfg, NULL, 0, NULL, 0, NULL),
        "publish without a batch or tensor rejected");
}

/* DS gstnvdspreprocess.cpp attach_user_meta_at_batch_level: a batch the
 * custom library did not turn into a tensor still carries a preprocess
 * batch meta, with tensor_meta NULL, the units' ROI metas and the
 * target-unique-ids. The meta copies like any other. */
static void test_publish_rois_without_tensor(void)
{
    NvDsPreprocessCfg cfg;
    cfg.target_unique_ids = {3, 4};
    RgbaFrame f(4, 4, 1, 1, 1);
    NvBufSurfaceParams converted = {};
    NvDsRoiMeta rois[2] = {};
    for (int i = 0; i < 2; i++) {
        rois[i].roi.left = (float)i;
        rois[i].roi.top = 1.f;
        rois[i].roi.width = 2.f;
        rois[i].roi.height = 3.f;
        rois[i].frame_meta = f.frame;
        rois[i].converted_buffer = &converted;
    }
    CHECK(nvdspreprocess_publish_rois(f.batch, &cfg, rois, 2), "ROI-only meta attached");
    GstNvDsPreProcessBatchMeta *pm = NULL;
    int metas = 0;
    for (GList *l = f.batch->batch_user_meta_list; l; l = l->next) {
        auto *um = (NvDsUserMeta *)l->data;
        if (um->base_meta.meta_type != NVDS_PREPROCESS_BATCH_META)
            continue;
        metas++;
        pm = (GstNvDsPreProcessBatchMeta *)um->user_meta_data;
        if (pm) {
            auto *copy = (GstNvDsPreProcessBatchMeta *)um->base_meta.copy_func(um, NULL);
            CHECK(copy && !copy->tensor_meta && copy->roi_vector.size() == 2,
                  "ROI-only meta copies without a tensor");
            if (copy) {
                NvDsUserMeta tmp = {};
                tmp.user_meta_data = copy;
                um->base_meta.release_func(&tmp, NULL);
            }
        }
    }
    CHECK(metas == 1 && pm, "one preprocess batch meta");
    if (!pm)
        return;
    CHECK(pm->tensor_meta == NULL, "no tensor");
    CHECK((pm->target_unique_ids == std::vector<guint64>{3, 4}), "target-unique-ids kept");
    CHECK(pm->roi_vector.size() == 2 && pm->roi_vector[1].roi.left == 1.f &&
              pm->roi_vector[1].roi.height == 3.f && pm->roi_vector[0].frame_meta == f.frame,
          "ROI metas copied");
    CHECK(pm->roi_vector.size() == 2 && pm->roi_vector[0].converted_buffer == NULL,
          "converted buffers are not published");
}

static void test_unsupported_surface_format_rejected(void)
{
    NvBufSurfaceCreateParams params = {};
    params.width = 2;
    params.height = 2;
    params.colorFormat = NVBUF_COLOR_FORMAT_GRAY8;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *surface = NULL;
    CHECK(NvBufSurfaceCreate(&surface, 1, &params) == 0, "create GRAY8 surface");
    if (!surface)
        return;
    surface->numFilled = 1;
    GstBuffer *buf = gst_buffer_new();
    gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf), g_quark_from_static_string("nvbufsurface"),
                              surface, destroy_test_surface);
    NvDsBatchMeta *batch = nvds_create_batch_meta(1);
    NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
    nvds_add_frame_meta_to_batch(batch, frame);
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 2, 2};
    guint meta_id = 0;
    CHECK(!nvdspreprocess_attach_tensor(buf, batch, NULL, &cfg, 0, &meta_id),
          "surface outside the NV12/RGBA caps is rejected");
    nvds_destroy_batch_meta(batch);
    gst_buffer_unref(buf);
}

static void test_copy_shares_frame_and_object_snapshots(void)
{
    NvDsPreprocessCfg cfg;
    cfg.process_on_frame = FALSE;
    cfg.network_input_shape = {2, 3, 1, 1};
    RgbaFrame f(4, 4, 9, 9, 9);
    f.frame->source_id = 3;
    NvDsObjectMeta *a = add_object(f.batch, f.frame, 1, 0, 0, 0, 2, 2);
    NvDsObjectMeta *b = add_object(f.batch, f.frame, 1, 0, 2, 2, 2, 2);
    /* Two groups select the same object twice. */
    NvDsPreprocessGroup g;
    cfg.groups.push_back(g);
    cfg.groups.push_back(g);
    cfg.network_input_shape = {4, 3, 1, 1};
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
          "object tensor prepared");
    NvDsBatchMeta *copy = (NvDsBatchMeta *)nvds_batch_meta_copy_func(f.batch, NULL);
    GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(copy);
    CHECK(pm && pm->roi_vector.size() == 4, "copied ROIs");
    if (pm && pm->roi_vector.size() == 4) {
        CHECK(pm->roi_vector[0].frame_meta == pm->roi_vector[1].frame_meta &&
                  pm->roi_vector[0].frame_meta->source_id == 3,
              "ROIs of one frame share one copied frame");
        CHECK(pm->roi_vector[0].object_meta == pm->roi_vector[2].object_meta &&
                  pm->roi_vector[0].object_meta != a && pm->roi_vector[1].object_meta != b,
              "the same object selected twice shares one copied object");
    }
    nvds_destroy_batch_meta(copy);
}

static void test_sequence_api_without_device(void)
{
    CHECK(nvdspreprocess_sequence_open(NULL, NULL, 0) == NULL, "sequence open without config");
    NvDsPreprocessCfg plain;
    CHECK(nvdspreprocess_sequence_open(&plain, NULL, 0) == NULL,
          "non-sequence config opens no sequence session");
    NvDsPreprocessCfg four;
    four.sequence_custom = TRUE;
    four.custom_lib_path = "/nonexistent-dir/libseq.so";
    four.network_input_shape = {1, 3, 4, 4};
    CHECK(nvdspreprocess_sequence_open(&four, NULL, 0) == NULL &&
              four.error_reason.find("five dimensions") != std::string::npos,
          "sequence session needs an N,C,S,H,W shape");
    NvDsPreprocessCfg five = four;
    five.error_reason.clear();
    five.network_input_shape = {1, 3, 2, 4, 4};
    void *session = nvdspreprocess_sequence_open(&five, NULL, 0);
    CHECK(session == NULL && !five.error_reason.empty(),
          "sequence session without a device or library reports why");
    CHECK(five.error_reason.find("failed to load") == std::string::npos ||
              five.error_reason.find("/nonexistent-dir/libseq.so") != std::string::npos,
          "a library that fails to load is named in the reason");
    nvdspreprocess_sequence_close(session);
    nvdspreprocess_sequence_close(NULL);
    RgbaFrame f(1, 1, 1, 1, 1);
    guint meta_id = 0;
    CHECK(!nvdspreprocess_sequence_push(NULL, f.buf, f.batch, &f.vf, &five, 0, &meta_id),
          "push without a session fails");
}

static GstMessage *run_until_message(GstElement *pipe)
{
    GstBus *bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    GstMessage *msg = gst_bus_timed_pop_filtered(
        bus, 10 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    return msg;
}

static std::string error_text(GstMessage *msg)
{
    std::string text;
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        text = e ? e->message : "";
        g_clear_error(&e);
        g_free(dbg);
    }
    return text;
}

static void test_sequence_config_on_element_without_device(void)
{
    if (nvdspreprocess_hip_available())
        return;
    std::string path = write_temp_config(".txt", "[property]\n"
                                                 "network-input-shape=1;3;2;4;4\n"
                                                 "network-input-order=2\n"
                                                 "custom-lib-path=/nonexistent-dir/libseq.so\n"
                                                 "custom-tensor-preparation-function="
                                                 "CustomSequenceTensorPreparation\n");
    gchar *launch = g_strdup_printf("videotestsrc num-buffers=1 ! "
                                    "video/x-raw,format=RGBA,width=4,height=4,framerate=1/1 ! "
                                    "nvdspreprocess config-file=%s ! fakesink sync=false",
                                    path.c_str());
    GstElement *pipe = gst_parse_launch(launch, NULL);
    CHECK(pipe != NULL, "parse sequence pipeline");
    if (pipe) {
        GstMessage *msg = run_until_message(pipe);
        std::string text = error_text(msg);
        CHECK(text.find("nvdspreprocess config invalid") == 0 &&
                  text.find("HIP device") != std::string::npos,
              "sequence preprocessing without a device fails the pipeline with the reason");
        if (msg)
            gst_message_unref(msg);
        gst_object_unref(pipe);
    }
    g_free(launch);
    unlink(path.c_str());
}

static GstPadProbeReturn count_preprocess_meta(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    int *count = (int *)user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = buf ? gst_buffer_get_nvds_batch_meta(buf) : NULL;
    if (!batch)
        return GST_PAD_PROBE_OK;
    for (GList *l = batch->batch_user_meta_list; l; l = l->next) {
        auto *um = (NvDsUserMeta *)l->data;
        if (um && um->base_meta.meta_type == NVDS_PREPROCESS_BATCH_META)
            (*count)++;
    }
    return GST_PAD_PROBE_OK;
}

static void test_disabled_element_passes_through(void)
{
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=2 ! "
                         "video/x-raw,format=RGBA,width=4,height=4,framerate=1/1 ! "
                         "nvdspreprocess name=pre enable=false ! fakesink sync=false",
                         NULL);
    CHECK(pipe != NULL, "parse disabled pipeline");
    if (!pipe)
        return;
    GstElement *pre = gst_bin_get_by_name(GST_BIN(pipe), "pre");
    GstPad *src = gst_element_get_static_pad(pre, "src");
    int count = 0;
    gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, count_preprocess_meta, &count, NULL);
    wait_eos(pipe, "disabled preprocess EOS", 10 * GST_SECOND);
    CHECK(count == 0, "enable=false attaches no preprocess tensor");
    gst_object_unref(src);
    gst_object_unref(pre);
    gst_object_unref(pipe);
}

static GstPadProbeReturn swap_config_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)info;
    GstElement *pre = gst_pad_get_parent_element(pad);
    g_object_set(pre, "config-file", (const char *)user, NULL);
    gst_object_unref(pre);
    return GST_PAD_PROBE_REMOVE;
}

static void test_invalid_config_set_while_streaming_fails(void)
{
    char missing[256];
    snprintf(missing, sizeof missing, "/tmp/nvdspreprocess-gone-%ld.txt", (long)getpid());
    unlink(missing);
    GstElement *pipe = gst_parse_launch("videotestsrc num-buffers=3 ! "
                                        "video/x-raw,format=RGBA,width=4,height=4,framerate=1/1 ! "
                                        "nvdspreprocess name=pre ! fakesink sync=false",
                                        NULL);
    CHECK(pipe != NULL, "parse streaming config pipeline");
    if (!pipe)
        return;
    GstElement *pre = gst_bin_get_by_name(GST_BIN(pipe), "pre");
    GstPad *sink = gst_element_get_static_pad(pre, "sink");
    gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, swap_config_probe, missing, NULL);
    GstMessage *msg = run_until_message(pipe);
    std::string text = error_text(msg);
    CHECK(text.find("nvdspreprocess config invalid") == 0 &&
              text.find("No such file or directory") != std::string::npos,
          "a config-file that fails to load stops the stream with the loader error");
    if (msg)
        gst_message_unref(msg);
    gst_object_unref(sink);
    gst_object_unref(pre);
    gst_object_unref(pipe);
}

static void test_roi_clipped_to_frame(void)
{
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {3, 3, 1, 1};
    NvDsPreprocessGroup group;
    group.process_on_roi = TRUE;
    group.rois.push_back({0, {{-2.f, -2.f, 10.f, 10.f}, {1.f, 1.f, 0.5f, 0.5f}}});
    cfg.groups.push_back(group);
    RgbaFrame f(4, 4, 50, 50, 50);
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
          "out-of-frame ROI tensor prepared");
    GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(f.batch);
    CHECK(pm && pm->roi_vector.size() == 2, "every ROI kept");
    /* A ROI starting past the frame fails the buffer:
     * test_degenerate_config_roi_fails_the_frame. */
    if (pm && pm->roi_vector.size() == 2) {
        const NvDsRoiMeta &a = pm->roi_vector[0];
        const NvDsRoiMeta &c = pm->roi_vector[1];
        CHECK(a.roi.left == 0 && a.roi.top == 0 && a.roi.width == 4 && a.roi.height == 4,
              "ROI larger than the frame is clipped to the frame");
        CHECK(c.roi.left == 1 && c.roi.top == 1 && c.roi.width == 1 && c.roi.height == 1,
              "sub-pixel ROI samples one whole pixel");
        CHECK(tensor_float_at(pm->tensor_meta, 3) == 50.f, "clipped ROI samples frame pixels");
    }
}

static void test_shape_layouts(void)
{
    {
        NvDsPreprocessCfg cfg;
        cfg.network_input_order = 1;
        cfg.network_input_shape = {1, 2, 2, 3};
        RgbaFrame f(2, 2, 1, 2, 3);
        guint meta_id = 0;
        CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
              "NHWC 4D tensor prepared");
        GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(f.batch);
        CHECK(pm && pm->tensor_meta->tensor_shape == std::vector<int>({1, 2, 2, 3}),
              "network-input-shape N;H;W;C published for NHWC");
        if (pm)
            CHECK(tensor_float_at(pm->tensor_meta, 0) == 1.f &&
                      tensor_float_at(pm->tensor_meta, 1) == 2.f &&
                      tensor_float_at(pm->tensor_meta, 2) == 3.f,
                  "NHWC interleaves channels per pixel");
    }
    {
        NvDsPreprocessCfg cfg;
        cfg.network_input_shape = {3, 2, 2};
        RgbaFrame f(2, 2, 1, 2, 3);
        guint meta_id = 0;
        CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
              "NCHW 3D tensor prepared");
        GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(f.batch);
        CHECK(pm && pm->tensor_meta->tensor_shape == std::vector<int>({1, 3, 2, 2}),
              "C;H;W shape gains the batch dimension");
        if (pm)
            CHECK(tensor_float_at(pm->tensor_meta, 0) == 1.f &&
                      tensor_float_at(pm->tensor_meta, 4) == 2.f &&
                      tensor_float_at(pm->tensor_meta, 8) == 3.f,
                  "NCHW stores one plane per channel");
    }
}

static void test_roi_gather_extent_bounds(void)
{
    CHECK(!nvdspreprocess_roi_gather_safe_extents(0, 1, 1, 1), "zero-width source rejected");
    CHECK(!nvdspreprocess_roi_gather_safe_extents(1, 1, 1, 0), "zero-height destination rejected");
    CHECK(!nvdspreprocess_roi_gather_safe_extents(0x40000000u, 1, 1, 1),
          "row pitch past 32 bits rejected");
}

static void test_tensor_failure_fails_stream(void)
{
    std::string path = write_temp_config(".txt", "[property]\n"
                                                 "network-input-shape=1;3;4;4\n"
                                                 "custom-lib-path=" FAIL_LIB_4 "\n"
                                                 "custom-tensor-preparation-function="
                                                 "CustomTensorPreparation\n");
    gchar *launch = g_strdup_printf("videotestsrc num-buffers=1 ! "
                                    "video/x-raw,format=RGBA,width=4,height=4,framerate=1/1 ! "
                                    "nvdspreprocess config-file=%s ! fakesink sync=false",
                                    path.c_str());
    GstElement *pipe = gst_parse_launch(launch, NULL);
    CHECK(pipe != NULL, "parse failing custom-lib pipeline");
    if (pipe) {
        GstMessage *msg = run_until_message(pipe);
        CHECK(error_text(msg) == "nvdspreprocess tensor preparation failed",
              "a failing custom library stops the stream");
        if (msg)
            gst_message_unref(msg);
        gst_object_unref(pipe);
    }
    g_free(launch);
    unlink(path.c_str());
}

static int g_invalid_property_warnings;

static void count_invalid_property(const gchar *domain, GLogLevelFlags level, const gchar *message,
                                   gpointer user)
{
    (void)domain;
    (void)level;
    (void)user;
    if (message && strstr(message, "invalid property id"))
        g_invalid_property_warnings++;
}

/* GObject contract: an id the class never installed is reported through
 * G_OBJECT_WARN_INVALID_PROPERTY_ID and changes no installed property. */
static void test_invalid_property_id_warns(void)
{
    GstElement *e = make_pre();
    if (!e)
        return;
    GObjectClass *klass = G_OBJECT_GET_CLASS(e);
    GParamSpec *bogus =
        g_param_spec_int("not-a-preprocess-property", NULL, NULL, 0, 10, 0, G_PARAM_READWRITE);
    g_param_spec_ref_sink(bogus);
    GValue value = G_VALUE_INIT;
    g_value_init(&value, G_TYPE_INT);
    g_value_set_int(&value, 3);
    g_invalid_property_warnings = 0;
    GLogFunc previous = g_log_set_default_handler(count_invalid_property, NULL);
    klass->set_property(G_OBJECT(e), 4242, &value, bogus);
    klass->get_property(G_OBJECT(e), 4242, &value, bogus);
    g_log_set_default_handler(previous, NULL);
    CHECK(g_invalid_property_warnings == 2, "unknown property id warns on set and get");
    guint uid = 0;
    g_object_get(e, "unique-id", &uid, NULL);
    CHECK(uid == 15, "unknown property id leaves unique-id at its default");
    g_value_unset(&value);
    g_param_spec_unref(bogus);
    gst_object_unref(e);
}

/* A buffer smaller than its negotiated caps cannot be mapped as a video frame.
 * Without an NvBufSurface there is nothing to read, so the element fails the
 * stream rather than publishing a tensor from out-of-bounds memory. */
static void test_unmappable_buffer_fails_stream(void)
{
    GstElement *pipe =
        gst_parse_launch("appsrc name=src format=time "
                         "caps=video/x-raw,format=RGBA,width=4,height=4,framerate=1/1 ! "
                         "nvdspreprocess ! fakesink sync=false",
                         NULL);
    CHECK(pipe != NULL, "parse short-buffer pipeline");
    if (!pipe)
        return;
    GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    GstBus *bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    GstBuffer *tiny = gst_buffer_new_allocate(NULL, 1, NULL);
    GST_BUFFER_PTS(tiny) = 0;
    GstFlowReturn pushed = GST_FLOW_OK;
    g_signal_emit_by_name(src, "push-buffer", tiny, &pushed);
    gst_buffer_unref(tiny);
    g_signal_emit_by_name(src, "end-of-stream", &pushed);
    GstMessage *msg = gst_bus_timed_pop_filtered(
        bus, 10 * GST_SECOND, (GstMessageType)(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
    CHECK(error_text(msg) == "nvdspreprocess tensor preparation failed",
          "a buffer that cannot be mapped stops the stream");
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(src);
    gst_object_unref(pipe);
}

/* Before caps are negotiated the element has no frame geometry. A buffer that
 * reaches transform_ip then still carries batch metadata (one frame) but no
 * tensor, and the buffer is not an error. */
static void test_buffer_before_caps_gets_batch_meta_only(void)
{
    GstElement *e = make_pre();
    if (!e)
        return;
    GstBaseTransformClass *bt = GST_BASE_TRANSFORM_GET_CLASS(e);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, 64, NULL);
    CHECK(bt->transform_ip(GST_BASE_TRANSFORM(e), buf) == GST_FLOW_OK,
          "buffer without caps is passed on");
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    CHECK(batch && g_list_length(batch->frame_meta_list) == 1,
          "a buffer without batch metadata gains a one-frame batch");
    CHECK(batch && batch->batch_user_meta_list == NULL, "no tensor without frame geometry");
    gst_buffer_unref(buf);
    gst_object_unref(e);
}

/* ---- Open custom-lib helper ABI (custom_preprocess.h). ---- */

static void test_custom_prepare_rejects_invalid_arguments(void)
{
    float host[12] = {};
    CustomPrepRoi roi = {};
    roi.width = roi.height = 2.f;
    CHECK(nvdspreprocess_custom_prepare(NULL, "", host, 1, 3, 2, 2, &roi, 1) != 0,
          "no library path rejected");
    CHECK(nvdspreprocess_custom_prepare("", "", host, 1, 3, 2, 2, &roi, 1) != 0,
          "empty library path rejected");
    CHECK(nvdspreprocess_custom_prepare(CUSTOM2D_LIB, "", NULL, 1, 3, 2, 2, &roi, 1) != 0,
          "no tensor rejected");
    CHECK(nvdspreprocess_custom_prepare(CUSTOM2D_LIB, "", host, 0, 3, 2, 2, &roi, 1) != 0,
          "empty batch rejected");
    CHECK(nvdspreprocess_custom_prepare(CUSTOM2D_LIB, "", host, 1, 3, 2, 2, &roi, 0) != 0,
          "no ROI rejected");

    /* Evidence needs a ROI to describe; without one nothing is written. */
    std::string evidence = write_temp_config(".jsonl", "");
    g_setenv("MAINSTREAM_643_EVIDENCE", evidence.c_str(), TRUE);
    nvdspreprocess_evidence_prepared(1, "1", "input", "1;3;2;2", NULL, 0, 0);
    g_unsetenv("MAINSTREAM_643_EVIDENCE");
    gchar *contents = NULL;
    gsize length = 1;
    CHECK(g_file_get_contents(evidence.c_str(), &contents, &length, NULL) && length == 0,
          "evidence without a ROI writes nothing");
    g_free(contents);
    unlink(evidence.c_str());
}

/* ---- ROI and conversion edge cases from the config contract. ---- */

/* gstnvdspreprocess.cpp process-on-roi frame path: a configured ROI is clipped
 * to the frame (width = frame width - left when it runs past the edge), then
 * scale_and_fill_data() raises STREAM/FAILED "crop_rect_params dimensions are
 * zero" for a zero width or height and "out of boundary" for left/top past the
 * frame. The buffer fails; there is no whole-frame fallback. */
static bool frame_roi_prepares(const char *roi, int w, int h)
{
    std::string text = std::string("[property]\n"
                                   "network-input-shape=1;3;1;1\n"
                                   "[group-0]\n"
                                   "src-ids=0\n"
                                   "process-on-roi=1\n"
                                   "roi-params-src-0=") +
                       roi + "\n";
    std::string path = write_temp_config(".txt", text.c_str());
    NvDsPreprocessCfg cfg;
    CHECK(nvdspreprocess_cfg_parse(&cfg, path.c_str()), "ROI config parses");
    RgbaFrame f(w, h, 30, 30, 30);
    guint meta_id = 0;
    bool ok = nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id);
    unlink(path.c_str());
    return ok;
}

static void test_degenerate_config_roi_fails_the_frame(void)
{
    CHECK(!frame_roi_prepares("1;1;0;0", 4, 2), "zero-area ROI fails the frame");
    CHECK(!frame_roi_prepares("1;1;0;1", 4, 2), "zero-width ROI fails the frame");
    CHECK(!frame_roi_prepares("1;1;1;0", 4, 2), "zero-height ROI fails the frame");
    CHECK(!frame_roi_prepares("4;0;2;2", 4, 2), "ROI starting at the right edge fails");
    CHECK(!frame_roi_prepares("0;5;2;2", 4, 2), "ROI starting below the frame fails");
    CHECK(frame_roi_prepares("2;0;9;9", 4, 2), "ROI past the edge is clipped, not refused");
}

/* Object mode with process-on-all-objects=0: should_process_object() skips an
 * object only when roi.left + roi.width <= rect.left, roi.top + roi.height <=
 * rect.top, rect.left + rect.width <= roi.left or rect.top + rect.height <=
 * roi.top. A zero-width ROI is a line: objects straddling it are kept. */
static void test_zero_width_object_roi_is_a_line(void)
{
    std::string path = write_temp_config(".txt", "[property]\n"
                                                 "process-on-frame=0\n"
                                                 "network-input-shape=4;3;1;1\n"
                                                 "[group-0]\n"
                                                 "src-ids=0\n"
                                                 "process-on-all-objects=0\n"
                                                 "roi-params-src-0=4;0;0;8\n");
    NvDsPreprocessCfg cfg;
    CHECK(nvdspreprocess_cfg_parse(&cfg, path.c_str()), "object ROI config parses");
    RgbaFrame f(8, 8, 30, 30, 30);
    NvDsObjectMeta *across = add_object(f.batch, f.frame, 1, 0, 2, 2, 4, 4);
    add_object(f.batch, f.frame, 1, 0, 5, 2, 2, 2); /* right of the line */
    add_object(f.batch, f.frame, 1, 0, 0, 2, 4, 2); /* ends on the line */
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
          "object tensor prepared");
    GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(f.batch);
    CHECK(pm && pm->roi_vector.size() == 1 && pm->roi_vector[0].object_meta == across,
          "only the object straddling the zero-width ROI is kept");
    unlink(path.c_str());
}

/* nvdspreprocess_lib initLib / normalization_mean_subtraction_impl_initialize:
 * setScaleOffsets(factor, offsets) runs only when pixel-normalization-factor
 * > 0. Otherwise the tensor keeps m_Scale = 1.0 and no channel offsets. "nan"
 * parses as a float and is not > 0, so pixels pass through unscaled. */
static void test_non_positive_normalization_keeps_unit_scale(void)
{
    for (const char *factor : {"nan", "0", "-2"}) {
        for (int dtype : {0, 1, 2, 3, 4, 5, 6, 7}) {
            std::string text = std::string("[property]\nnetwork-input-shape=1;3;1;1\n"
                                           "offsets=1;2;3\npixel-normalization-factor=") +
                               factor + "\ntensor-data-type=" + std::to_string(dtype) + "\n";
            std::string path = write_temp_config(".txt", text.c_str());
            NvDsPreprocessCfg cfg;
            CHECK(nvdspreprocess_cfg_parse(&cfg, path.c_str()), "factor config parses");
            RgbaFrame f(1, 1, 10, 20, 30);
            guint meta_id = 0;
            CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
                  "tensor prepared");
            GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(f.batch);
            double v[3] = {-1, -1, -1};
            if (pm) {
                const void *raw = pm->tensor_meta->raw_tensor_buffer;
                for (int c = 0; c < 3; c++) {
                    switch (dtype) {
                        case 0:
                            v[c] = ((const float *)raw)[c];
                            break;
                        case 1:
                            v[c] = ((const uint8_t *)raw)[c];
                            break;
                        case 2:
                            v[c] = ((const int8_t *)raw)[c];
                            break;
                        case 3:
                            v[c] = ((const uint32_t *)raw)[c];
                            break;
                        case 4:
                            v[c] = ((const int32_t *)raw)[c];
                            break;
                        case 5:
                            v[c] = (double)((const int64_t *)raw)[c];
                            break;
                        case 6:
                            v[c] = (double)((const uint64_t *)raw)[c];
                            break;
                        default:
                            v[c] = (double)((const _Float16 *)raw)[c];
                            break;
                    }
                }
            }
            if (!(v[0] == 10 && v[1] == 20 && v[2] == 30))
                fprintf(stderr, "  factor %s dtype %d: %g %g %g\n", factor, dtype, v[0], v[1],
                        v[2]);
            CHECK(v[0] == 10 && v[1] == 20 && v[2] == 30,
                  "non-positive factor: scale 1, offsets unused");
            unlink(path.c_str());
        }
    }
}

/* A frame described only by an NvBufSurface (no mapped GstVideoFrame). */
struct SurfaceBuffer {
    NvBufSurfaceParams params = {};
    NvBufSurface surface = {};
    GstBuffer *buf = nullptr;
    NvDsBatchMeta *batch = nullptr;

    SurfaceBuffer(NvBufSurfaceMemType mem, void *data, uint32_t pitch)
    {
        params.width = 2;
        params.height = 2;
        params.pitch = pitch;
        params.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
        params.layout = NVBUF_LAYOUT_PITCH;
        params.dataPtr = data;
        params.dataSize = 64;
        params.planeParams.num_planes = 1;
        params.planeParams.width[0] = 2;
        params.planeParams.height[0] = 2;
        params.planeParams.pitch[0] = pitch;
        params.planeParams.bytesPerPix[0] = 4;
        surface.batchSize = 1;
        surface.numFilled = 1;
        surface.memType = mem;
        surface.surfaceList = &params;
        buf = gst_buffer_new();
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(buf),
                                  g_quark_from_static_string("nvbufsurface"), &surface, NULL);
        batch = nvds_create_batch_meta(1);
        NvDsFrameMeta *frame = nvds_acquire_frame_meta_from_pool(batch);
        nvds_add_frame_meta_to_batch(batch, frame);
    }
    ~SurfaceBuffer()
    {
        nvds_destroy_batch_meta(batch);
        gst_buffer_unref(buf);
    }
};

/* NvBufSurface memType says where dataPtr lives (nvbufsurface.h). A surface
 * the CPU cannot map, a device pitch that does not fit a GstVideoFrame
 * stride, and device memory without a HIP device are all rejected: the host
 * sampler never reads dataPtr as host memory. */
static void test_surfaces_the_host_cannot_read_are_rejected(void)
{
    guint8 pixels[64];
    memset(pixels, 0x5a, sizeof pixels);
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 2, 2};
    guint meta_id = 0;
    {
        SurfaceBuffer s(NVBUF_MEM_SYSTEM, pixels, 8);
        CHECK(!nvdspreprocess_attach_tensor(s.buf, s.batch, NULL, &cfg, 0, &meta_id) &&
                  s.batch->batch_user_meta_list == NULL,
              "system surface the allocator cannot map is rejected");
    }
    {
        SurfaceBuffer s(NVBUF_MEM_CUDA_DEVICE, pixels, 0x80000000u);
        CHECK(!nvdspreprocess_attach_tensor(s.buf, s.batch, NULL, &cfg, 0, &meta_id) &&
                  s.batch->batch_user_meta_list == NULL,
              "device pitch past INT_MAX is rejected");
    }
    {
        SurfaceBuffer s(NVBUF_MEM_CUDA_DEVICE, NULL, 8);
        CHECK(!nvdspreprocess_attach_tensor(s.buf, s.batch, NULL, &cfg, 0, &meta_id) &&
                  s.batch->batch_user_meta_list == NULL,
              "device surface without a data pointer is rejected");
    }
    if (!nvdspreprocess_hip_available()) {
        SurfaceBuffer s(NVBUF_MEM_CUDA_DEVICE, pixels, 8);
        CHECK(!nvdspreprocess_attach_tensor(s.buf, s.batch, NULL, &cfg, 0, &meta_id) &&
                  s.batch->batch_user_meta_list == NULL,
              "device memory without a HIP device is rejected");
    }
    CHECK(meta_id == 0, "rejected surfaces consume no tensor meta ID");
}

/* Every RGBA pixel distinct, so a 1:1 tensor shows any misplaced sample. */
static void fill_distinct_rgba(GstVideoFrame *vf)
{
    for (int y = 0; y < GST_VIDEO_FRAME_HEIGHT(vf); y++) {
        guint8 *row = (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(vf, 0) +
                      (size_t)y * GST_VIDEO_FRAME_PLANE_STRIDE(vf, 0);
        for (int x = 0; x < GST_VIDEO_FRAME_WIDTH(vf); x++) {
            row[x * 4 + 0] = (guint8)(10 + 40 * y + 10 * x);
            row[x * 4 + 1] = (guint8)(100 + 40 * y + 10 * x);
            row[x * 4 + 2] = (guint8)(200 + 20 * y + 5 * x);
            row[x * 4 + 3] = 255;
        }
    }
}

/* NCHW tensor of a 2x2 frame at 2x2 equals the frame, channel by channel. */
static bool tensor_matches_frame_2x2(NvDsBatchMeta *batch)
{
    GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(batch);
    if (!pm || pm->tensor_meta->tensor_shape != std::vector<int>({1, 3, 2, 2}))
        return false;
    bool ok = true;
    for (int y = 0; y < 2; y++) {
        for (int x = 0; x < 2; x++) {
            ok &= tensor_float_at(pm->tensor_meta, (size_t)(0 * 4 + y * 2 + x)) ==
                  (float)(10 + 40 * y + 10 * x);
            ok &= tensor_float_at(pm->tensor_meta, (size_t)(1 * 4 + y * 2 + x)) ==
                  (float)(100 + 40 * y + 10 * x);
            ok &= tensor_float_at(pm->tensor_meta, (size_t)(2 * 4 + y * 2 + x)) ==
                  (float)(200 + 20 * y + 5 * x);
        }
    }
    return ok;
}

/* Link-boundary failure injection (-Wl,--wrap in CMakeLists.txt). Each
 * countdown fails the Nth call after it is set; 0 disarms. */
static int g_fail_surface_create_at;
static int g_fail_roi_gather_at;
/* Map failure is selected by its flags and index: the element maps its
 * source copy write-only at index 0 and the gathered batch read-only at
 * index -1; nvds_roi_gather's own maps use other flags. */
static int g_fail_map_armed;
static NvBufSurfaceMemMapFlags g_fail_map_type;
static int g_fail_map_index;
static size_t g_fail_alloc_size;

static bool fail_now(int *countdown)
{
    if (*countdown <= 0)
        return false;
    return --*countdown == 0;
}

extern "C" {
int __real_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batch, NvBufSurfaceCreateParams *p);
int __real_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type);
int __real_nvds_roi_gather(NvBufSurface *src, uint32_t src_index, const NvDsRoiBox *rois,
                           uint32_t num_rois, NvBufSurface *dst, int bilinear);
void *__real_malloc(size_t size);
void *__real_calloc(size_t count, size_t size);

int __wrap_NvBufSurfaceCreate(NvBufSurface **surf, uint32_t batch, NvBufSurfaceCreateParams *p)
{
    if (fail_now(&g_fail_surface_create_at))
        return -1;
    return __real_NvBufSurfaceCreate(surf, batch, p);
}

int __wrap_NvBufSurfaceMap(NvBufSurface *surf, int index, int plane, NvBufSurfaceMemMapFlags type)
{
    if (g_fail_map_armed && type == g_fail_map_type && index == g_fail_map_index) {
        g_fail_map_armed = 0;
        return -1;
    }
    return __real_NvBufSurfaceMap(surf, index, plane, type);
}

int __wrap_nvds_roi_gather(NvBufSurface *src, uint32_t src_index, const NvDsRoiBox *rois,
                           uint32_t num_rois, NvBufSurface *dst, int bilinear)
{
    if (fail_now(&g_fail_roi_gather_at))
        return -1;
    return __real_nvds_roi_gather(src, src_index, rois, num_rois, dst, bilinear);
}

/* Fails the first allocation of exactly g_fail_alloc_size bytes. calloc is
 * covered too because the compiler may fold malloc+memset into calloc. */
void *__wrap_malloc(size_t size)
{
    if (g_fail_alloc_size && size == g_fail_alloc_size) {
        g_fail_alloc_size = 0;
        return NULL;
    }
    return __real_malloc(size);
}

void *__wrap_calloc(size_t count, size_t size)
{
    if (g_fail_alloc_size && count && size && count * size == g_fail_alloc_size) {
        g_fail_alloc_size = 0;
        return NULL;
    }
    return __real_calloc(count, size);
}
}

/* The RGBA crop/scale fast path (nvds_roi_gather on system surfaces) is an
 * optimization: when any of its steps fails, the host sampler produces the
 * same tensor. */
static void test_roi_gather_failure_falls_back_to_host_sampler(void)
{
    if (nvdspreprocess_hip_available())
        return; /* the HIP path does not use the host fast path */
    struct Step {
        int create_at;
        int gather_at;
        int map_armed;
        NvBufSurfaceMemMapFlags map_type;
        int map_index;
        const char *tag;
    } steps[] = {
        {1, 0, 0, NVBUF_MAP_READ, 0, "source surface allocation fails"},
        {2, 0, 0, NVBUF_MAP_READ, 0, "destination surface allocation fails"},
        {0, 0, 1, NVBUF_MAP_WRITE, 0, "source surface map fails"},
        {0, 1, 0, NVBUF_MAP_READ, 0, "ROI gather fails"},
        {0, 0, 1, NVBUF_MAP_READ, -1, "destination surface map fails"},
    };
    for (const Step &step : steps) {
        NvDsPreprocessCfg cfg;
        cfg.network_input_shape = {1, 3, 2, 2};
        RgbaFrame f(2, 2, 0, 0, 0);
        fill_distinct_rgba(&f.vf);
        guint meta_id = 0;
        g_fail_surface_create_at = step.create_at;
        g_fail_roi_gather_at = step.gather_at;
        g_fail_map_armed = step.map_armed;
        g_fail_map_type = step.map_type;
        g_fail_map_index = step.map_index;
        gboolean ok = nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id);
        CHECK(g_fail_surface_create_at == 0 && g_fail_roi_gather_at == 0 && g_fail_map_armed == 0,
              step.tag);
        g_fail_surface_create_at = g_fail_roi_gather_at = g_fail_map_armed = 0;
        CHECK(ok && tensor_matches_frame_2x2(f.batch), step.tag);
    }
    /* Reference: the fast path itself gives the same values. */
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 2, 2};
    RgbaFrame f(2, 2, 0, 0, 0);
    fill_distinct_rgba(&f.vf);
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id) &&
              tensor_matches_frame_2x2(f.batch),
          "RGBA fast path matches the frame");
}

/* Frames and ROIs too large for the fast path's int indexing are still
 * sampled correctly, by the host sampler. */
static void test_extents_past_fast_path_range_sample_correctly(void)
{
    if (nvdspreprocess_hip_available())
        return; /* host sampler only */
    /* A 1-pixel-wide frame whose 64-byte-aligned copy would pass INT_MAX
     * bytes; only its first row is ever read for a 1x1 tensor. */
    {
        NvDsPreprocessCfg cfg;
        cfg.network_input_shape = {1, 3, 1, 1};
        guint8 pixel[4] = {11, 22, 33, 255};
        GstVideoFrame tall = {};
        /* GstVideoInfo refuses a size this large; describe the frame directly. */
        gst_video_info_set_format(&tall.info, GST_VIDEO_FORMAT_RGBA, 1, 1);
        tall.info.height = INT_MAX / 4;
        tall.info.stride[0] = 4;
        tall.data[0] = pixel;
        GstBuffer *buf = gst_buffer_new();
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        nvds_add_frame_meta_to_batch(batch, nvds_acquire_frame_meta_from_pool(batch));
        NvDsPreprocessGroup group;
        group.process_on_roi = TRUE;
        group.rois.push_back({0, {{0.f, 0.f, 1.f, 1.f}}});
        cfg.groups.push_back(group);
        guint meta_id = 0;
        CHECK(nvdspreprocess_attach_tensor(buf, batch, &tall, &cfg, 0, &meta_id),
              "very tall frame tensor prepared");
        GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(batch);
        CHECK(pm && tensor_float_at(pm->tensor_meta, 0) == 11.f &&
                  tensor_float_at(pm->tensor_meta, 1) == 22.f &&
                  tensor_float_at(pm->tensor_meta, 2) == 33.f,
              "very tall frame samples its first pixel");
        nvds_destroy_batch_meta(batch);
        gst_buffer_unref(buf);
    }
    /* A 65536-wide tensor of a 32769-wide ROI: W * roi width passes INT_MAX. */
    {
        NvDsPreprocessCfg cfg;
        cfg.network_input_shape = {1, 3, 1, 65536};
        RgbaFrame f(32769, 1, 0, 0, 0);
        guint8 *row = (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&f.vf, 0);
        row[0] = 7;
        row[32768 * 4] = 9;
        guint meta_id = 0;
        CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
              "wide ROI tensor prepared");
        GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(f.batch);
        /* Nearest sampling: tensor x maps to frame x * 32769 / 65536. */
        CHECK(pm && tensor_float_at(pm->tensor_meta, 0) == 7.f &&
                  tensor_float_at(pm->tensor_meta, 65535) == 9.f,
              "wide ROI keeps its first and last columns");
    }
}

/* Frame rows past 2^24 are not all representable as float, the type of the
 * ROI rectangle (NvOSD_RectParams). The published ROI must still lie inside
 * the frame, and every sample must come from inside the frame.
 * 16777219 rounds up to 16777220 as a float. The buffer holds one extra row
 * with a sentinel colour after the frame's last row, so a read past the frame
 * shows up as a wrong pixel without a sanitizer. */
static void test_rows_past_float_precision_stay_in_frame(void)
{
    if (nvdspreprocess_hip_available())
        return; /* host sampler only */
    const int fh = 16777219;
    const size_t stride = 4;
    std::vector<guint8> pixels((size_t)(fh + 1) * stride, 10);
    guint8 *last = &pixels[(size_t)(fh - 1) * stride];
    last[0] = last[1] = last[2] = 200;
    guint8 *beyond = &pixels[(size_t)fh * stride];
    beyond[0] = beyond[1] = beyond[2] = 99;
    GstVideoFrame frame = {};
    /* GstVideoInfo refuses a size this large; describe the frame directly. */
    gst_video_info_set_format(&frame.info, GST_VIDEO_FORMAT_RGBA, 1, 1);
    frame.info.height = fh;
    frame.info.stride[0] = (gint)stride;
    frame.data[0] = pixels.data();

    struct Case {
        bool full_frame;
        const char *tag;
    } cases[] = {
        {false, "ROI reaching past the last row"},
        {true, "whole-frame ROI"},
    };
    for (const Case &c : cases) {
        NvDsPreprocessCfg cfg;
        /* Two tensor rows. Letterboxing keeps the full-frame RGBA copy of the
         * nvds_roi_gather fast path (about 1 GiB here) out of the test. */
        cfg.network_input_shape = {1, 3, 2, 1};
        cfg.maintain_aspect_ratio = TRUE;
        if (!c.full_frame) {
            NvDsPreprocessGroup group;
            group.process_on_roi = TRUE;
            /* Starts on the last row (16777218, exact) and asks for 5 rows. */
            group.rois.push_back({0, {{0.f, 16777218.f, 1.f, 5.f}}});
            cfg.groups.push_back(group);
        }
        GstBuffer *buf = gst_buffer_new();
        NvDsBatchMeta *batch = nvds_create_batch_meta(1);
        nvds_add_frame_meta_to_batch(batch, nvds_acquire_frame_meta_from_pool(batch));
        guint meta_id = 0;
        CHECK(nvdspreprocess_attach_tensor(buf, batch, &frame, &cfg, 0, &meta_id), c.tag);
        GstNvDsPreProcessBatchMeta *pm = first_preprocess_meta(batch);
        CHECK(pm && pm->roi_vector.size() == 1, c.tag);
        if (pm && pm->roi_vector.size() == 1) {
            const NvDsRoiMeta &roi = pm->roi_vector[0];
            CHECK((double)roi.roi.top + (double)roi.roi.height <= (double)fh &&
                      roi.roi.height >= 1.f,
                  "published ROI lies inside the frame");
            bool no_sentinel = true;
            for (size_t i = 0; i < 6; i++)
                no_sentinel &= tensor_float_at(pm->tensor_meta, i) != 99.f;
            CHECK(no_sentinel, "no sample is read past the last row");
            if (!c.full_frame) {
                CHECK(roi.roi.top == 16777218.f && roi.roi.height == 1.f,
                      "ROI is clipped to the last row");
                /* A 1x1 ROI letterboxed into a 1x2 tensor: row 0 is the last
                 * frame row, row 1 is padding. NCHW index = c * 2 + y. */
                bool last_row = true;
                for (size_t c = 0; c < 3; c++) {
                    last_row &= tensor_float_at(pm->tensor_meta, c * 2) == 200.f;
                    last_row &= tensor_float_at(pm->tensor_meta, c * 2 + 1) == 0.f;
                }
                CHECK(last_row, "tensor samples the last frame row, then pads");
            }
        }
        nvds_destroy_batch_meta(batch);
        gst_buffer_unref(buf);
    }
}

/* A host allocation failure while preparing or converting the tensor fails
 * the request and publishes nothing. */
static void test_tensor_allocation_failure_publishes_nothing(void)
{
    if (nvdspreprocess_hip_available())
        return; /* HIP tensors are not host allocations */
    /* maintain-aspect-ratio keeps the RGBA fast path (and its surface
     * allocations) out of the way. 3x5 pixels, three channels. */
    const size_t floats = 3 * 3 * 5;
    struct Case {
        int dtype;
        size_t bytes;
        const char *tag;
    } cases[] = {
        {0, floats * sizeof(float), "float staging allocation fails"},
        {2, floats * sizeof(int8_t), "INT8 conversion allocation fails"},
    };
    for (const Case &c : cases) {
        NvDsPreprocessCfg cfg;
        cfg.network_input_shape = {1, 3, 3, 5};
        cfg.maintain_aspect_ratio = TRUE;
        cfg.tensor_data_type = c.dtype;
        RgbaFrame f(5, 3, 1, 2, 3);
        guint meta_id = 6;
        g_fail_alloc_size = c.bytes;
        CHECK(!nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id), c.tag);
        CHECK(g_fail_alloc_size == 0, "the injected allocation was reached");
        g_fail_alloc_size = 0;
        CHECK(f.batch->batch_user_meta_list == NULL && meta_id == 6,
              "allocation failure publishes no tensor and no meta ID");
    }
}

/* nvds_batch_meta_copy_func copies user meta through copy_func; a NULL result
 * means the copy carries no payload. Releasing such a meta is a no-op. */
static void test_preprocess_meta_copy_without_payload(void)
{
    if (nvdspreprocess_hip_available())
        return; /* a HIP tensor copy is a device allocation */
    NvDsPreprocessCfg cfg;
    cfg.network_input_shape = {1, 3, 3, 5};
    RgbaFrame f(5, 3, 4, 5, 6);
    guint meta_id = 0;
    CHECK(nvdspreprocess_attach_tensor(f.buf, f.batch, &f.vf, &cfg, 0, &meta_id),
          "tensor for copy prepared");
    /* The tensor copy cannot allocate: the copied meta has no payload. */
    g_fail_alloc_size = 3 * 3 * 5 * sizeof(float);
    NvDsBatchMeta *copy = (NvDsBatchMeta *)nvds_batch_meta_copy_func(f.batch, NULL);
    CHECK(g_fail_alloc_size == 0, "the tensor copy allocation was reached");
    g_fail_alloc_size = 0;
    CHECK(copy && copy->batch_user_meta_list && first_preprocess_meta(copy) == NULL,
          "failed tensor copy yields a meta without payload");
    CHECK(first_preprocess_meta(f.batch) != NULL, "source meta is untouched");
    /* Copying a meta without payload again yields no payload. */
    NvDsBatchMeta *again = copy ? (NvDsBatchMeta *)nvds_batch_meta_copy_func(copy, NULL) : NULL;
    CHECK(again && again->batch_user_meta_list && first_preprocess_meta(again) == NULL,
          "a payload-less meta copies as payload-less");
    if (again)
        nvds_destroy_batch_meta(again);
    if (copy)
        nvds_destroy_batch_meta(copy);
}

/* The plugin file registers the DeepStream element name. Runs in its own
 * process so the static registration in main() does not clash. */
static int run_plugin_mode(void)
{
    GError *err = NULL;
    GstPlugin *plugin = gst_plugin_load_file(PREPROCESS_PLUGIN_PATH, &err);
    CHECK(plugin != NULL, "load nvdspreprocess plugin file");
    g_clear_error(&err);
    if (plugin) {
        CHECK(strcmp(gst_plugin_get_name(plugin), "nvdspreprocess") == 0, "plugin name");
        gst_object_unref(plugin);
    }
    /* GST_PLUGIN_DEFINE exports gst_plugin_<name>_get_desc (GStreamer >= 1.14). */
    void *module = dlopen(PREPROCESS_PLUGIN_PATH, RTLD_NOW | RTLD_LOCAL);
    CHECK(module != NULL, "open nvdspreprocess plugin module");
    void *symbol = module ? dlsym(module, "gst_plugin_nvdspreprocess_get_desc") : NULL;
    if (symbol) {
        auto get_desc = (const GstPluginDesc *(*)(void))symbol;
        const GstPluginDesc *desc = get_desc();
        CHECK(desc && strcmp(desc->name, "nvdspreprocess") == 0 &&
                  desc->major_version == GST_VERSION_MAJOR && desc->plugin_init != NULL,
              "plugin descriptor names nvdspreprocess");
    }
    else {
        CHECK(0, "plugin exports its descriptor getter");
    }
    if (module)
        dlclose(module);
    GstElementFactory *factory = gst_element_factory_find("nvdspreprocess");
    CHECK(factory != NULL, "plugin provides the nvdspreprocess element");
    if (factory) {
        GstElement *e = gst_element_factory_create(factory, NULL);
        CHECK(e != NULL, "create element from plugin");
        if (e)
            gst_object_unref(e);
        gst_object_unref(factory);
    }
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdspreprocess plugin: all checks passed\n");
    return 0;
}

/* GST_PLUGIN_DEFINE also exports gst_plugin_<name>_register(), which
 * registers the same plugin statically. Its own process, for the same reason
 * as run_plugin_mode(). */
static int run_plugin_register_mode(void)
{
    void *module = dlopen(PREPROCESS_PLUGIN_PATH, RTLD_NOW | RTLD_LOCAL);
    CHECK(module != NULL, "open nvdspreprocess plugin module");
    void *symbol = module ? dlsym(module, "gst_plugin_nvdspreprocess_register") : NULL;
    CHECK(symbol != NULL, "plugin exports its static register function");
    if (symbol) {
        ((void (*)(void))symbol)();
        GstPlugin *plugin = gst_registry_find_plugin(gst_registry_get(), "nvdspreprocess");
        CHECK(plugin != NULL, "registered plugin is in the registry");
        if (plugin)
            gst_object_unref(plugin);
        GstElement *e = gst_element_factory_make("nvdspreprocess", NULL);
        CHECK(e != NULL, "statically registered plugin provides nvdspreprocess");
        if (e)
            gst_object_unref(e);
    }
    /* The plugin stays loaded: its element type is registered in GLib. */
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdspreprocess plugin register: all checks passed\n");
    return 0;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc > 1 && strcmp(argv[1], "plugin") == 0)
        return run_plugin_mode();
    if (argc > 1 && strcmp(argv[1], "plugin-register") == 0)
        return run_plugin_register_mode();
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
    test_config_ini_full_key_set();
    test_config_out_of_range_rejected();
    test_config_yaml_syntax();
    test_custom_lib_path_resolution();
    test_open_custom_lib_normalizes_and_fills_batch();
    test_custom_lib_failures_reject_tensor();
    test_bgr_and_gray_color_formats();
    test_nv12_frame_converts_bt601();
    test_nv12_system_surface_input();
    test_batch_without_frame_meta_uses_whole_frame();
    test_attach_tensor_rejects_invalid_requests();
    test_publish_rois_without_tensor();
    test_unsupported_surface_format_rejected();
    test_copy_shares_frame_and_object_snapshots();
    test_roi_clipped_to_frame();
    test_shape_layouts();
    test_roi_gather_extent_bounds();
    test_sequence_api_without_device();
    test_sequence_config_on_element_without_device();
    test_disabled_element_passes_through();
    test_invalid_config_set_while_streaming_fails();
    test_tensor_failure_fails_stream();
    test_invalid_property_id_warns();
    test_unmappable_buffer_fails_stream();
    test_buffer_before_caps_gets_batch_meta_only();
    test_custom_prepare_rejects_invalid_arguments();
    test_degenerate_config_roi_fails_the_frame();
    test_zero_width_object_roi_is_a_line();
    test_non_positive_normalization_keeps_unit_scale();
    test_surfaces_the_host_cannot_read_are_rejected();
    test_roi_gather_failure_falls_back_to_host_sampler();
    test_extents_past_fast_path_range_sample_correctly();
    test_tensor_allocation_failure_publishes_nothing();
    test_preprocess_meta_copy_without_payload();
    test_rows_past_float_precision_stay_in_frame();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdspreprocess: all checks passed\n");
    return 0;
}
