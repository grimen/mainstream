/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvinfer (packet nvinfer, Refs #55).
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
static void test_config_reload_and_invalid_numbers(void)
{
    char dir[] = "/tmp/nvinfer-reload-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp reload");
    char path[256];
    snprintf(path, sizeof path, "%s/config.txt", dir);
    NvInferCfg cfg;
    nvinfer_cfg_init(&cfg);
    const char *configs[] = {
        "[property]\nbatch-size=4\ninterval=3\n",
        "[property]\nbatch-size=2\n",
        "[property]\nbatch-size=-1\n",
        "[property]\nbatch-size=abc\n",
        "[property]\nbatch-size=2junk\n",
        "[property]\nbatch-size=4294967296\n",
        "[property]\ninfer-dims=3;-1;224\n",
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
        } else {
            CHECK(!ok && err, "invalid numeric config rejected with error");
            CHECK(cfg.batch_size == 2 && cfg.interval == 0,
                  "failed parse preserves last valid configuration");
        }
        g_clear_error(&err);
    }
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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvinfer_register(NULL), "register");
    test_factory_name();
    test_md_property_names_present();
    test_property_defaults();
    test_property_roundtrip();
    test_caps_templates();
    test_config_known_keys();
    test_config_reload_and_invalid_numbers();
    test_secondary_config_keys();
    test_dummy_passthrough();
    test_dummy_secondary_eos();
    test_no_closed_link_edges(argv[0]);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvinfer: all checks passed\n");
    return 0;
}
