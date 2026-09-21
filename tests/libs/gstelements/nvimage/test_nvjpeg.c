/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvjpegdec / nvjpegenc (issue #199, Refs #55).
 *
 * Derived from DS 9.1 Gst-nvjpegdec / Gst-nvjpegenc public property tables
 * BEFORE implementation:
 *   https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_plugin_gst-nvjpegdec.html
 *   https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_plugin_gst-nvjpegenc.html
 *
 * Rank ≥ PRIMARY so Savant decodebin rank-find succeeds.
 * Roundtrip: RGB → nvjpegenc → nvjpegdec → fakesink ≥1 buffer + EOS.
 * SKIP that live path if jpegenc/jpegdec (and VA jpeg siblings) are absent.
 * GST_PLUGIN_SYSTEM_PATH is not cleared (videotestsrc/appsrc must remain).
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>

#include "gstnvimage.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static guint factory_rank(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    guint rank;
    if (!f)
        return GST_RANK_NONE;
    rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f));
    gst_object_unref(f);
    return rank;
}

/* DS 9.1 Gst-nvjpegdec table (mixed-case Enableperf preserved). */
static const char *k_nvjpegdec_props[] = {
    "Enableperf", "gpu-id",       "idct-method", "mjpegdecode", "needs-buffer-pool",
    "nv12output", "out-mem-type", "rgbaoutput",  "yuy2output",
};

/* DS 9.1 Gst-nvjpegenc table. */
static const char *k_nvjpegenc_props[] = {
    "quality",
    "Enableperf",
    "Idct-method",
    "OutputGray",
};

static GstElement *make_named(const char *name)
{
    GstElement *e = gst_element_factory_make(name, NULL);
    CHECK(e != NULL, name);
    return e;
}

static void test_factories_and_rank(void)
{
    GstElement *dec = make_named("nvjpegdec");
    GstElement *enc = make_named("nvjpegenc");
    CHECK(factory_rank("nvjpegdec") >= GST_RANK_PRIMARY, "nvjpegdec rank >= PRIMARY");
    CHECK(factory_rank("nvjpegenc") >= GST_RANK_PRIMARY, "nvjpegenc rank >= PRIMARY");
    if (dec)
        gst_object_unref(dec);
    if (enc)
        gst_object_unref(enc);
}

static void test_props(const char *factory, const char **names, size_t n)
{
    GstElement *e = make_named(factory);
    GObjectClass *klass;
    size_t i;
    if (!e)
        return;
    klass = G_OBJECT_GET_CLASS(e);
    for (i = 0; i < n; i++) {
        CHECK(g_object_class_find_property(klass, names[i]) != NULL, names[i]);
    }
    gst_object_unref(e);
}

static void test_defaults_and_roundtrip_props(void)
{
    GstElement *dec = make_named("nvjpegdec");
    GstElement *enc = make_named("nvjpegenc");
    gboolean perf = TRUE, mjpeg = FALSE, pool = FALSE, nv12 = TRUE, rgba = TRUE, yuy2 = TRUE;
    gboolean hw = FALSE, gray = TRUE;
    guint gpu = 99, quality = 0;
    gint idct = -1, mem = -1;
    if (dec) {
        g_object_get(dec, "Enableperf", &perf, "gpu-id", &gpu, "idct-method", &idct, "mjpegdecode",
                     &mjpeg, "needs-buffer-pool", &pool, "nv12output", &nv12, "out-mem-type", &mem,
                     "rgbaoutput", &rgba, "yuy2output", &yuy2, "hw-decode", &hw, NULL);
        CHECK(perf == FALSE, "Enableperf default false");
        CHECK(gpu == 0, "gpu-id default 0");
        CHECK(idct == 1, "idct-method default 1 (ifast)");
        CHECK(mjpeg == TRUE, "mjpegdecode default true");
        CHECK(pool == TRUE, "needs-buffer-pool default true");
        CHECK(nv12 == FALSE && rgba == FALSE && yuy2 == FALSE, "output flags default false");
        CHECK(mem == 0, "out-mem-type default 0");
        CHECK(hw == TRUE, "hw-decode default true");
        g_object_set(dec, "gpu-id", 2u, "idct-method", 0, "Enableperf", TRUE, NULL);
        gpu = 0;
        idct = 9;
        perf = FALSE;
        g_object_get(dec, "gpu-id", &gpu, "idct-method", &idct, "Enableperf", &perf, NULL);
        CHECK(gpu == 2 && idct == 0 && perf == TRUE, "nvjpegdec prop roundtrip");
        gst_object_unref(dec);
    }
    if (enc) {
        g_object_get(enc, "quality", &quality, "Enableperf", &perf, "Idct-method", &idct,
                     "OutputGray", &gray, NULL);
        CHECK(quality == 90, "quality default 90");
        CHECK(perf == FALSE, "enc Enableperf default false");
        CHECK(idct == 1, "Idct-method default 1");
        CHECK(gray == FALSE, "OutputGray default false");
        g_object_set(enc, "quality", 75u, "OutputGray", TRUE, NULL);
        quality = 0;
        gray = FALSE;
        g_object_get(enc, "quality", &quality, "OutputGray", &gray, NULL);
        CHECK(quality == 75 && gray == TRUE, "nvjpegenc prop roundtrip");
        gst_object_unref(enc);
    }
}

static gboolean caps_has_name(GstCaps *caps, const char *name)
{
    guint i, n;
    if (!caps)
        return FALSE;
    n = gst_caps_get_size(caps);
    for (i = 0; i < n; i++) {
        if (g_strcmp0(gst_structure_get_name(gst_caps_get_structure(caps, i)), name) == 0)
            return TRUE;
    }
    return FALSE;
}

static void test_caps_templates(void)
{
    GstElement *dec = make_named("nvjpegdec");
    GstElement *enc = make_named("nvjpegenc");
    GstPad *pad;
    GstCaps *caps;
    if (dec) {
        pad = gst_element_get_static_pad(dec, "sink");
        CHECK(pad != NULL, "nvjpegdec sink");
        caps = gst_pad_query_caps(pad, NULL);
        CHECK(caps_has_name(caps, "image/jpeg"), "nvjpegdec sink image/jpeg");
        if (caps)
            gst_caps_unref(caps);
        if (pad)
            gst_object_unref(pad);
        pad = gst_element_get_static_pad(dec, "src");
        caps = pad ? gst_pad_query_caps(pad, NULL) : NULL;
        CHECK(caps_has_name(caps, "video/x-raw"), "nvjpegdec src video/x-raw");
        if (caps)
            gst_caps_unref(caps);
        if (pad)
            gst_object_unref(pad);
        gst_object_unref(dec);
    }
    if (enc) {
        pad = gst_element_get_static_pad(enc, "src");
        caps = pad ? gst_pad_query_caps(pad, NULL) : NULL;
        CHECK(caps_has_name(caps, "image/jpeg"), "nvjpegenc src image/jpeg");
        if (caps)
            gst_caps_unref(caps);
        if (pad)
            gst_object_unref(pad);
        gst_object_unref(enc);
    }
}

static void test_system_path_intact(void)
{
    CHECK(have_factory("videotestsrc"), "videotestsrc visible");
    CHECK(have_factory("appsrc"), "appsrc visible");
    CHECK(have_factory("fakesink"), "fakesink visible");
}

static GstPadProbeReturn count_buf(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    guint *n = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        (*n)++;
    return GST_PAD_PROBE_OK;
}

static gboolean have_jpeg_encoder(void)
{
    return have_factory("jpegenc") || have_factory("vajpegenc") || have_factory("avenc_mjpeg");
}

static gboolean have_jpeg_decoder(void)
{
    return have_factory("jpegdec") || have_factory("vajpegdec") || have_factory("avdec_mjpeg");
}

static void test_roundtrip_or_skip(void)
{
    GError *err = NULL;
    GstElement *pipe, *sink;
    GstPad *sinkpad;
    GstBus *bus;
    GstMessage *msg;
    guint nbuf = 0;
    GstStateChangeReturn sr;

    if (!have_factory("videotestsrc") || !have_jpeg_encoder() || !have_jpeg_decoder()) {
        printf("SKIP nvjpegenc→nvjpegdec roundtrip: need videotestsrc and jpegenc/jpegdec "
               "(or VA/av jpeg siblings)\n");
        return;
    }
    pipe = gst_parse_launch("videotestsrc num-buffers=3 ! "
                            "video/x-raw,format=RGB,width=64,height=64,framerate=10/1 ! "
                            "nvjpegenc ! nvjpegdec ! fakesink name=sink sync=false",
                            &err);
    CHECK(pipe != NULL, "roundtrip parse");
    if (!pipe) {
        if (err) {
            fprintf(stderr, "parse: %s\n", err->message);
            g_error_free(err);
        }
        return;
    }
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    if (sinkpad)
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buf, &nbuf, NULL);
    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "roundtrip PLAYING");
    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL, "roundtrip bus");
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL roundtrip: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "roundtrip EOS");
        CHECK(nbuf >= 1, "roundtrip >=1 buffer");
    }
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (sinkpad)
        gst_object_unref(sinkpad);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_image_register(NULL), "register");
    test_factories_and_rank();
    test_props("nvjpegdec", k_nvjpegdec_props, G_N_ELEMENTS(k_nvjpegdec_props));
    test_props("nvjpegenc", k_nvjpegenc_props, G_N_ELEMENTS(k_nvjpegenc_props));
    test_defaults_and_roundtrip_props();
    test_caps_templates();
    test_system_path_intact();
    test_roundtrip_or_skip();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvjpeg: all checks passed\n");
    return 0;
}
