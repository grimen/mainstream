/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvv4l2h264enc / nvv4l2h265enc / nvv4l2h26xenc (packet B5).
 *
 * Derived from docs/research/contracts/nvv4l2-properties.md (encoder table)
 * and NVIDIA DS 9.1 gst-nvvideo4linux2 public docs BEFORE implementation.
 *
 * CPU CI has no x264enc / vah264enc: property surface + caps templates must
 * pass without those plugins. A real-frame encode MAY skip.
 */
#include <stdio.h>
#include <string.h>
#include <gst/gst.h>
#include "gstnvv4l2enc.h"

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

static GstElement *make_enc(const char *name)
{
    GstElement *e = gst_element_factory_make(name, NULL);
    CHECK(e != NULL, name);
    return e;
}

/* Encoder rows from nvv4l2-properties.md (NVIDIA names, mixed-case preserved). */
static const char *k_md_encoder_props[] = {
    "aq",
    "bitrate",
    "capture-io-mode",
    "control-rate",
    "enable-lossless",
    "EnableMVBufferMeta",
    "EnableTwopassCBR",
    "gpu-id",
    "iframeinterval",
    "insert-sps-pps",
    "maxbitrate",
    "maxperf-enable",
    "MeasureEncoderLatency",
    "output-io-mode",
    "peak-bitrate",
    "preset-level",
    "Profile",
    "ratecontrol-enable",
};

/* Packet B5 extras that the truncated md table still names in the brief, plus hw-encode. */
static const char *k_extra_props[] = {
    "idrinterval", "qp-range", "vbv-size", "hw-encode", "profile",
};

/*
 * Contract fixture: NVIDIA property → x264enc / vah264enc mapping (packet B5).
 * Properties not listed are accepted + logged-once no-op on the chosen backend.
 */
static const struct {
    const char *nv;
    const char *x264;
    const char *va;
} k_backend_map[] = {
    {"bitrate", "bitrate := nv/1000 (kbit/s)", "bitrate := nv/1000 (kbit/s)"},
    {"iframeinterval", "key-int-max", "key-int-max"},
    {"control-rate", "0/1 bitrate mode; 2 → quant", "rate-control cbr/vbr/cqp"},
    {"insert-aud", "aud", "aud"},
    {"insert-sps-pps", "repeat-headers via option-string", "(no-op if absent)"},
    {"num-B-Frames", "bframes", "(no-op if absent)"},
    {"preset-level", "speed-preset", "quality-factor / no-op"},
    {"disable-cabac", "cabac inverted", "cabac inverted"},
    {"hw-encode", "(selects backend)", "(selects VA vs SW vs dummy)"},
};

static void test_factory_all_three_names(void)
{
    static const char *names[] = {"nvv4l2h264enc", "nvv4l2h265enc", "nvv4l2h26xenc"};
    for (int i = 0; i < 3; i++) {
        GstElement *e = make_enc(names[i]);
        if (e)
            gst_object_unref(e);
    }
}

static void test_md_property_names_present(void)
{
    static const char *names[] = {"nvv4l2h264enc", "nvv4l2h265enc", "nvv4l2h26xenc"};
    for (int n = 0; n < 3; n++) {
        GstElement *e = make_enc(names[n]);
        if (!e)
            continue;
        GObjectClass *klass = G_OBJECT_GET_CLASS(e);
        for (size_t i = 0; i < G_N_ELEMENTS(k_md_encoder_props); i++) {
            GParamSpec *ps = g_object_class_find_property(klass, k_md_encoder_props[i]);
            CHECK(ps != NULL, k_md_encoder_props[i]);
        }
        for (size_t i = 0; i < G_N_ELEMENTS(k_extra_props); i++) {
            GParamSpec *ps = g_object_class_find_property(klass, k_extra_props[i]);
            CHECK(ps != NULL, k_extra_props[i]);
        }
        gst_object_unref(e);
    }
}

static void test_mapping_fixture_names_exist(void)
{
    GstElement *e = make_enc("nvv4l2h264enc");
    if (!e)
        return;
    GObjectClass *klass = G_OBJECT_GET_CLASS(e);
    for (size_t i = 0; i < G_N_ELEMENTS(k_backend_map); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, k_backend_map[i].nv);
        CHECK(ps != NULL, k_backend_map[i].nv);
    }
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    static const char *names[] = {"nvv4l2h264enc", "nvv4l2h265enc", "nvv4l2h26xenc"};
    for (int n = 0; n < 3; n++) {
        GstElement *e = make_enc(names[n]);
        if (!e)
            continue;
        guint bitrate = 0, iframe = 0, idr = 0, gpu = 99, vbv = 0, maxbr = 1, peak = 1, aq = 99;
        gint control = -1, preset = -1, profile = -1, io_cap = -1, io_out = -1, tune = -1;
        gboolean hw = FALSE, rc_en = FALSE, insert = TRUE, lossless = TRUE;
        g_object_get(e, "bitrate", &bitrate, "iframeinterval", &iframe, "control-rate", &control,
                     "hw-encode", &hw, "idrinterval", &idr, "gpu-id", &gpu, "vbv-size", &vbv,
                     "preset-level", &preset, "Profile", &profile, "ratecontrol-enable", &rc_en,
                     "insert-sps-pps", &insert, "enable-lossless", &lossless, "capture-io-mode",
                     &io_cap, "output-io-mode", &io_out, "maxbitrate", &maxbr, "peak-bitrate",
                     &peak, "aq", &aq, "tuning-info-id", &tune, NULL);
        CHECK(bitrate == 4000000, "bitrate default 4000000");
        CHECK(iframe == 30, "iframeinterval default 30");
        CHECK(control == 1, "control-rate default 1 (constant_bitrate)");
        CHECK(hw == TRUE, "hw-encode default TRUE");
        CHECK(idr == 256, "idrinterval default 256");
        CHECK(gpu == 0, "gpu-id default 0");
        CHECK(vbv == 4000000, "vbv-size default 4000000");
        CHECK(preset == 1, "preset-level default 1 UltraFastPreset");
        CHECK(profile == 0, "Profile default 0");
        CHECK(rc_en == TRUE, "ratecontrol-enable default true");
        CHECK(insert == FALSE, "insert-sps-pps default false");
        CHECK(lossless == FALSE, "enable-lossless default false");
        CHECK(io_cap == 0 && io_out == 0, "io-mode default auto");
        CHECK(maxbr == 0 && peak == 0, "max/peak bitrate default 0");
        CHECK(aq == 0, "aq default 0");
        CHECK(tune == 2, "tuning-info-id default 2 LowLatencyPreset");
        gst_object_unref(e);
    }
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_enc("nvv4l2h264enc");
    if (!e)
        return;
    g_object_set(e, "bitrate", 2000000u, "iframeinterval", 15u, "control-rate", 0, "hw-encode",
                 FALSE, "gpu-id", 1u, "insert-sps-pps", TRUE, "qp-range", "20,30:30,40:10,20",
                 "Profile", 4, NULL);
    guint bitrate = 0, iframe = 0, gpu = 0;
    gint control = -1, profile = -1;
    gboolean hw = TRUE, insert = FALSE;
    gchar *qp = NULL;
    g_object_get(e, "bitrate", &bitrate, "iframeinterval", &iframe, "control-rate", &control,
                 "hw-encode", &hw, "gpu-id", &gpu, "insert-sps-pps", &insert, "qp-range", &qp,
                 "Profile", &profile, NULL);
    CHECK(bitrate == 2000000, "bitrate set 2000000");
    CHECK(iframe == 15, "iframeinterval set 15");
    CHECK(control == 0, "control-rate set 0");
    CHECK(hw == FALSE, "hw-encode set false");
    CHECK(gpu == 1, "gpu-id set 1");
    CHECK(insert == TRUE, "insert-sps-pps set true");
    CHECK(qp && strcmp(qp, "20,30:30,40:10,20") == 0, "qp-range roundtrip");
    CHECK(profile == 4, "Profile High");
    g_object_get(e, "profile", &profile, NULL);
    CHECK(profile == 4, "lowercase profile aliases Profile");
    g_object_set(e, "profile", 2, NULL);
    g_object_get(e, "Profile", &profile, NULL);
    CHECK(profile == 2, "Profile reflects lowercase profile");
    g_free(qp);
    gst_object_unref(e);
}

static void test_sink_caps_templates(void)
{
    static const char *names[] = {"nvv4l2h264enc", "nvv4l2h265enc", "nvv4l2h26xenc"};
    static const char *fmts[] = {"NV12", "I420", "RGBA", "BGRx"};
    for (int n = 0; n < 3; n++) {
        GstElement *e = make_enc(names[n]);
        if (!e)
            continue;
        GstPad *sink = gst_element_get_static_pad(e, "sink");
        CHECK(sink != NULL, "sink pad");
        GstCaps *caps = gst_pad_get_pad_template_caps(sink);
        CHECK(caps != NULL, "sink template caps");
        for (int i = 0; i < 4; i++) {
            GstCaps *one = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, fmts[i],
                                               "width", G_TYPE_INT, 64, "height", G_TYPE_INT, 64,
                                               "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
            CHECK(gst_caps_can_intersect(caps, one), fmts[i]);
            gst_caps_unref(one);
        }
        gst_caps_unref(caps);
        gst_object_unref(sink);
        gst_object_unref(e);
    }
}

static void test_src_caps_byte_stream(void)
{
    GstCaps *h264 = gst_caps_from_string("video/x-h264, stream-format=byte-stream");
    GstCaps *h265 = gst_caps_from_string("video/x-h265, stream-format=byte-stream");

    GstElement *e264 = make_enc("nvv4l2h264enc");
    if (e264) {
        GstPad *src = gst_element_get_static_pad(e264, "src");
        GstCaps *caps = gst_pad_get_pad_template_caps(src);
        CHECK(gst_caps_can_intersect(caps, h264), "h264enc src byte-stream");
        CHECK(!gst_caps_can_intersect(caps, h265), "h264enc src not hevc");
        gst_caps_unref(caps);
        gst_object_unref(src);
        gst_object_unref(e264);
    }

    GstElement *e265 = make_enc("nvv4l2h265enc");
    if (e265) {
        GstPad *src = gst_element_get_static_pad(e265, "src");
        GstCaps *caps = gst_pad_get_pad_template_caps(src);
        CHECK(gst_caps_can_intersect(caps, h265), "h265enc src byte-stream");
        CHECK(!gst_caps_can_intersect(caps, h264), "h265enc src not avc");
        gst_caps_unref(caps);
        gst_object_unref(src);
        gst_object_unref(e265);
    }

    GstElement *e26x = make_enc("nvv4l2h26xenc");
    if (e26x) {
        GstPad *src = gst_element_get_static_pad(e26x, "src");
        GstCaps *caps = gst_pad_get_pad_template_caps(src);
        CHECK(gst_caps_can_intersect(caps, h264), "h26xenc src h264 byte-stream");
        CHECK(gst_caps_can_intersect(caps, h265), "h26xenc src h265 byte-stream");
        gst_caps_unref(caps);
        gst_object_unref(src);
        gst_object_unref(e26x);
    }

    gst_caps_unref(h264);
    gst_caps_unref(h265);
}

static void run_dummy_pipeline(const char *factory, const char *label)
{
    gchar *desc = g_strdup_printf("videotestsrc num-buffers=2 ! "
                                  "video/x-raw,format=NV12,width=256,height=256,framerate=30/1 ! "
                                  "%s ! fakesink sync=false",
                                  factory);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, label);
    if (!pipe) {
        if (err) {
            fprintf(stderr, "parse %s: %s\n", label, err->message);
            g_error_free(err);
        }
        return;
    }
    GstBus *bus = gst_element_get_bus(pipe);
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "set PLAYING");
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL, "bus message");
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL pipeline %s: %s (%s)\n", label, e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS");
    }
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
}

static void test_dummy_bytestream_negotiates(void)
{
    run_dummy_pipeline("nvv4l2h264enc", "h264 dummy");
    run_dummy_pipeline("nvv4l2h265enc", "h265 dummy");
    run_dummy_pipeline("nvv4l2h26xenc", "h26x dummy");
}

static void test_real_encode_or_skip(void)
{
    gboolean have = have_factory("x264enc") || have_factory("vah264enc") ||
                    have_factory("vah264lpenc") || have_factory("x265enc") ||
                    have_factory("vah265enc");
    if (!have) {
        printf("SKIP encode of a real frame: no x264enc/x265enc/vah264enc\n");
        return;
    }
    const char *enc =
        have_factory("x264enc") || have_factory("vah264enc") || have_factory("vah264lpenc")
            ? "nvv4l2h264enc"
            : "nvv4l2h265enc";
    gchar *desc = g_strdup_printf("videotestsrc num-buffers=3 ! "
                                  "video/x-raw,format=NV12,width=256,height=256,framerate=30/1 ! "
                                  "%s ! fakesink sync=false",
                                  enc);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "real encode parse");
    if (!pipe) {
        if (err)
            g_error_free(err);
        return;
    }
    GstBus *bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "real encode EOS");
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
}

/* NVIDIA Profile selects the actual H.264 bitstream profile, not just a property value. */
static void test_software_h264_profiles(void)
{
    static const struct {
        gint value;
        const char *name;
    } profiles[] = {{0, "baseline"}, {2, "main"}, {4, "high"}};

    if (!have_factory("x264enc")) {
        printf("note: no x264enc for live H.264 profile check\n");
        return;
    }
    for (guint i = 0; i < G_N_ELEMENTS(profiles); i++) {
        gchar *desc = g_strdup("videotestsrc num-buffers=4 ! "
                               "video/x-raw,format=NV12,width=256,height=256,framerate=30/1 ! "
                               "nvv4l2h264enc name=nvenc hw-encode=false Profile=0 ! "
                               "fakesink sync=false");
        GError *err = NULL;
        GstElement *pipe = gst_parse_launch(desc, &err);
        g_free(desc);
        CHECK(pipe != NULL, "profile pipeline parses");
        if (!pipe) {
            g_clear_error(&err);
            continue;
        }
        GstElement *nvenc = gst_bin_get_by_name(GST_BIN(pipe), "nvenc");
        GstBus *bus = gst_element_get_bus(pipe);
        CHECK(gst_element_set_state(pipe, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
              "profile pipeline reaches READY");
        if (nvenc)
            g_object_set(nvenc, "Profile", profiles[i].value, NULL);
        GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
        CHECK(sr != GST_STATE_CHANGE_FAILURE, "profile pipeline starts");
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "profile pipeline reaches EOS");
        if (msg)
            gst_message_unref(msg);
        if (nvenc) {
            GstElement *inner = gst_bin_get_by_name(GST_BIN(nvenc), "enc");
            GstElementFactory *factory = inner ? gst_element_get_factory(inner) : NULL;
            const char *name =
                factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : "";
            CHECK(g_strcmp0(name, "x264enc") == 0, "host path uses real x264enc");
            if (inner)
                gst_object_unref(inner);
            GstPad *src = gst_element_get_static_pad(nvenc, "src");
            GstCaps *caps = src ? gst_pad_get_current_caps(src) : NULL;
            const GstStructure *st = caps ? gst_caps_get_structure(caps, 0) : NULL;
            const char *profile = st ? gst_structure_get_string(st, "profile") : NULL;
            CHECK(g_strcmp0(profile, profiles[i].name) == 0, "H.264 coded profile matches Profile");
            if (caps)
                gst_caps_unref(caps);
            if (src)
                gst_object_unref(src);
            gst_object_unref(nvenc);
        }
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_v4l2_enc_register(NULL), "register");
    test_factory_all_three_names();
    test_md_property_names_present();
    test_mapping_fixture_names_exist();
    test_property_defaults();
    test_property_roundtrip();
    test_sink_caps_templates();
    test_src_caps_byte_stream();
    test_dummy_bytestream_negotiates();
    test_real_encode_or_skip();
    test_software_h264_profiles();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvv4l2enc: all checks passed\n");
    return 0;
}
