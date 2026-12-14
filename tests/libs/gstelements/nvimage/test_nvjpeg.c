/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvjpegdec / nvjpegenc.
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
static guint g_critical_count;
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
        g_object_set(dec, "gpu-id", 2u, "idct-method", 0, "Enableperf", TRUE, "mjpegdecode", FALSE,
                     "needs-buffer-pool", FALSE, "out-mem-type", 1, "yuy2output", TRUE, NULL);
        gpu = 0;
        idct = 9;
        perf = FALSE;
        mjpeg = TRUE;
        pool = TRUE;
        mem = 0;
        yuy2 = FALSE;
        g_object_get(dec, "gpu-id", &gpu, "idct-method", &idct, "Enableperf", &perf, "mjpegdecode",
                     &mjpeg, "needs-buffer-pool", &pool, "out-mem-type", &mem, "yuy2output", &yuy2,
                     NULL);
        CHECK(gpu == 2 && idct == 0 && perf == TRUE && mjpeg == FALSE && pool == FALSE &&
                  mem == 1 && yuy2 == TRUE,
              "nvjpegdec prop roundtrip");
        gst_object_unref(dec);
    }
    if (enc) {
        g_object_get(enc, "quality", &quality, "Enableperf", &perf, "Idct-method", &idct,
                     "OutputGray", &gray, "gpu-id", &gpu, "hw-encode", &hw, NULL);
        CHECK(quality == 90, "quality default 90");
        CHECK(perf == FALSE, "enc Enableperf default false");
        CHECK(idct == 1, "Idct-method default 1");
        CHECK(gray == FALSE, "OutputGray default false");
        CHECK(gpu == 0, "enc gpu-id default 0");
        CHECK(hw == TRUE, "enc hw-encode default true");
        g_object_set(enc, "quality", 75u, "OutputGray", TRUE, "Enableperf", TRUE, "Idct-method", 2,
                     "gpu-id", 1u, "hw-encode", FALSE, NULL);
        quality = 0;
        gray = FALSE;
        perf = FALSE;
        idct = 0;
        gpu = 0;
        hw = TRUE;
        g_object_get(enc, "quality", &quality, "OutputGray", &gray, "Enableperf", &perf,
                     "Idct-method", &idct, "gpu-id", &gpu, "hw-encode", &hw, NULL);
        CHECK(quality == 75 && gray == TRUE && perf == TRUE && idct == 2 && gpu == 1 && hw == FALSE,
              "nvjpegenc prop roundtrip");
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
    return have_factory("jpegenc") || have_factory("avenc_mjpeg");
}

static gboolean have_jpeg_decoder(void)
{
    return have_factory("jpegdec") || have_factory("avdec_mjpeg");
}

static void count_critical(const gchar *domain, GLogLevelFlags level, const gchar *message,
                           gpointer user)
{
    (void)domain;
    (void)level;
    (void)user;
    g_critical_count++;
    fprintf(stderr, "GStreamer critical during nvjpeg lifecycle: %s\n", message);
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
                            "nvjpegenc hw-encode=false ! nvjpegdec hw-decode=false ! "
                            "fakesink name=sink sync=false",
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

/* JPEG SOF carries the number of image components: 1 gray, 3 color. */
static GstPadProbeReturn jpeg_components_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    GstMapInfo map;
    guint *components = user;
    gsize i;
    (void)pad;
    if (!buffer || !gst_buffer_map(buffer, &map, GST_MAP_READ))
        return GST_PAD_PROBE_OK;
    for (i = 0; i + 9 < map.size; i++) {
        if (map.data[i] == 0xff && (map.data[i + 1] == 0xc0 || map.data[i + 1] == 0xc2)) {
            *components = map.data[i + 9];
            break;
        }
    }
    gst_buffer_unmap(buffer, &map);
    return GST_PAD_PROBE_OK;
}

/* Public output switches must affect real buffers, not only GObject state. */
static void test_host_output_options(void)
{
    GError *err = NULL;
    GstElement *pipe, *enc, *dec, *sink, *inner;
    GstElementFactory *factory;
    GstPad *sinkpad, *encpad;
    GstBus *bus;
    GstMessage *msg;
    GstCaps *caps;
    const GstStructure *st;
    const char *format;
    guint nbuf = 0, components = 0;
    gint quality = -1;

    if (!have_factory("videotestsrc") || !have_factory("jpegenc") || !have_factory("jpegdec")) {
        printf("SKIP nvjpeg host output options: need videotestsrc/jpegenc/jpegdec\n");
        return;
    }
    pipe = gst_parse_launch("videotestsrc num-buffers=2 ! "
                            "video/x-raw,format=RGB,width=64,height=64,framerate=10/1 ! "
                            "nvjpegenc name=enc hw-encode=false OutputGray=true quality=72 ! "
                            "nvjpegdec name=dec hw-decode=false nv12output=true ! "
                            "fakesink name=sink sync=false",
                            &err);
    CHECK(pipe != NULL && err == NULL, "host options parse");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    enc = gst_bin_get_by_name(GST_BIN(pipe), "enc");
    dec = gst_bin_get_by_name(GST_BIN(pipe), "dec");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    sinkpad = gst_element_get_static_pad(sink, "sink");
    encpad = gst_element_get_static_pad(enc, "src");
    gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buf, &nbuf, NULL);
    gst_pad_add_probe(encpad, GST_PAD_PROBE_TYPE_BUFFER, jpeg_components_probe, &components, NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "host options PLAYING");
    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL host options: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "host options EOS");
        CHECK(nbuf == 2, "host options two frames");
        CHECK(components == 1, "OutputGray encodes one JPEG component");
    }
    caps = gst_pad_get_current_caps(sinkpad);
    st = caps ? gst_caps_get_structure(caps, 0) : NULL;
    format = st ? gst_structure_get_string(st, "format") : NULL;
    CHECK(g_strcmp0(format, "NV12") == 0, "nv12output negotiates NV12");
    if (caps)
        gst_caps_unref(caps);
    inner = gst_bin_get_by_name(GST_BIN(enc), "codec");
    factory = inner ? gst_element_get_factory(inner) : NULL;
    CHECK(factory &&
              g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), "jpegenc") == 0,
          "hw-encode=false selects host jpegenc");
    if (inner) {
        g_object_get(inner, "quality", &quality, NULL);
        CHECK(quality == 72, "quality reaches host jpegenc");
        gst_object_unref(inner);
    }
    inner = gst_bin_get_by_name(GST_BIN(dec), "codec");
    factory = inner ? gst_element_get_factory(inner) : NULL;
    CHECK(factory &&
              g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), "jpegdec") == 0,
          "hw-decode=false selects host jpegdec");
    if (inner)
        gst_object_unref(inner);
    if (msg)
        gst_message_unref(msg);

    /* Changing output options in READY must affect the next stream. */
    CHECK(gst_element_set_state(pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "host options return READY");
    CHECK(gst_element_get_state(pipe, NULL, NULL, 5 * GST_SECOND) != GST_STATE_CHANGE_FAILURE,
          "host options READY reached");
    components = 0;
    g_object_set(dec, "nv12output", FALSE, "rgbaoutput", FALSE, "yuy2output", TRUE, "out-mem-type",
                 1, NULL);
    g_object_set(enc, "OutputGray", FALSE, NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "host options yuy2/pinned PLAYING");
    /* Live updates while built forward quality and idct-method cleanly. */
    g_object_set(enc, "quality", 80u, "Idct-method", 0, NULL);
    g_object_set(dec, "idct-method", 0, NULL);
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "host options yuy2/pinned EOS");
    if (msg)
        gst_message_unref(msg);
    caps = gst_pad_get_current_caps(sinkpad);
    st = caps ? gst_caps_get_structure(caps, 0) : NULL;
    format = st ? gst_structure_get_string(st, "format") : NULL;
    CHECK(g_strcmp0(format, "YUY2") == 0, "yuy2output + pinned negotiates YUY2");
    if (caps)
        gst_caps_unref(caps);

    CHECK(gst_element_set_state(pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "host options return READY 2");
    CHECK(gst_element_get_state(pipe, NULL, NULL, 5 * GST_SECOND) != GST_STATE_CHANGE_FAILURE,
          "host options READY 2 reached");
    components = 0;
    g_object_set(dec, "nv12output", FALSE, "yuy2output", FALSE, "rgbaoutput", TRUE, "out-mem-type",
                 0, NULL);
    g_object_set(enc, "OutputGray", FALSE, NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "host options restart PLAYING");
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL host options restart: %s (%s)\n", e ? e->message : "?",
                dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "host options restart EOS");
        CHECK(nbuf == 6, "host options restart two more frames");
        CHECK(components == 3, "READY OutputGray change encodes color JPEG");
    }
    caps = gst_pad_get_current_caps(sinkpad);
    st = caps ? gst_caps_get_structure(caps, 0) : NULL;
    format = st ? gst_structure_get_string(st, "format") : NULL;
    CHECK(g_strcmp0(format, "RGBA") == 0, "READY output change negotiates RGBA");
    if (caps)
        gst_caps_unref(caps);
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(sinkpad);
    gst_object_unref(encpad);
    gst_object_unref(sink);
    gst_object_unref(dec);
    gst_object_unref(enc);
    gst_object_unref(pipe);
    g_clear_error(&err);
}

int main(int argc, char **argv)
{
    guint log_handler;
    gst_init(&argc, &argv);
    CHECK(gst_nv_image_register(NULL), "register");
    test_factories_and_rank();
    test_props("nvjpegdec", k_nvjpegdec_props, G_N_ELEMENTS(k_nvjpegdec_props));
    test_props("nvjpegenc", k_nvjpegenc_props, G_N_ELEMENTS(k_nvjpegenc_props));
    test_defaults_and_roundtrip_props();
    test_caps_templates();
    test_system_path_intact();
    log_handler = g_log_set_handler("GStreamer", G_LOG_LEVEL_CRITICAL, count_critical, NULL);
    test_roundtrip_or_skip();
    test_host_output_options();
    CHECK(g_critical_count == 0, "nvjpeg children must reach NULL before disposal");
    g_log_remove_handler("GStreamer", log_handler);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvjpeg: all checks passed\n");
    return 0;
}
