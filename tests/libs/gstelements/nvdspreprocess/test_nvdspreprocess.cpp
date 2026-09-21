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
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "gstnvdsmeta.h"
#include "gstnvdspreprocess.h"
#include "nvdsmeta.h"
#include "nvdspreprocess_meta.h"

#ifndef PREPROCESS_FIXTURE_DIR
#define PREPROCESS_FIXTURE_DIR "."
#endif

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvdspreprocess_register(NULL), "register");
    int gpu_only = argc > 1 && strcmp(argv[1], "gpu") == 0;
    if (gpu_only) {
        test_pipeline_tensor_meta(1);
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
    test_dummy_passthrough_eos();
    test_pipeline_tensor_meta(0);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdspreprocess: all checks passed\n");
    return 0;
}
