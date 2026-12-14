/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvv4l2decoder (decode packet).
 *
 * Derived from NVIDIA DS 9.1 gst-nvvideo4linux2 public decoder table
 * (https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_plugin_gst-nvvideo4linux2.html)
 * and docs/research/contracts/nvv4l2-properties.md BEFORE implementation.
 *
 * CPU CI has no vah264dec / avdec_h264 / x264enc: property surface + caps
 * templates must pass without those plugins. A real-frame decode MAY skip.
 * Dummy path: appsrc Annex-B AU → nvv4l2decoder → fakesink (no videotestsrc).
 */
#include <stdio.h>
#include <string.h>
#include <gst/gst.h>
#include "gstnvv4l2dec.h"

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

static GstElement *make_dec(void)
{
    GstElement *e = gst_element_factory_make("nvv4l2decoder", NULL);
    CHECK(e != NULL, "nvv4l2decoder");
    return e;
}

/* Decoder rows from the DS 9.1 public table (NVIDIA names preserved). */
static const char *k_md_decoder_props[] = {
    "capture-io-mode",
    "capture-buffer-dynamic-allocation",
    "cudadec-memtype",
    "disable-dpb",
    "drop-frame-interval",
    "extract-sei-type5-data",
    "enable-error-check",
    "enable-frame-type-reporting",
    "enable-full-frame",
    "enable-max-performance",
    "gpu-id",
    "low-latency-mode",
    "mjpeg",
    "num-extra-surfaces",
    "output-io-mode",
    "sei-uuid",
    "skip-frames",
};

/* Packet extra, matching B5's hw-encode: select VA vs SW vs dummy. */
static const char *k_extra_props[] = {
    "hw-decode",
};

/*
 * Contract fixture: NVIDIA property → VA / avdec mapping.
 * Properties not listed are accepted + logged-once no-op on the chosen backend.
 */
static const struct {
    const char *nv;
    const char *va;
    const char *sw;
} k_backend_map[] = {
    {"drop-frame-interval", "src-pad drop (every Nth frame)", "src-pad drop (every Nth frame)"},
    {"skip-frames", "(no-op if absent)", "skip non-reference/key frames when supported"},
    {"low-latency-mode", "low-latency if present", "(no-op if absent)"},
    {"gpu-id", "(no-op / device select)", "(no-op)"},
    {"cudadec-memtype", "(no-op on VA/SW)", "(no-op)"},
    {"num-extra-surfaces", "(no-op)", "(no-op)"},
    {"hw-decode", "(selects backend)", "(selects VA vs avdec vs dummy)"},
};

/* Structural Annex-B AU for dummy-backend CPU CI (not a golden). */
static const guint8 k_h264_au[] = {
    0x00, 0x00, 0x00, 0x01, 0x09, 0xf0, 0x00, 0x00, 0x00, 0x01, 0x67, 0x42, 0xc0, 0x0a, 0xda, 0x05,
    0x82, 0x17, 0x84, 0x42, 0x00, 0x00, 0x03, 0x00, 0x02, 0x00, 0x00, 0x03, 0x00, 0x79, 0x08, 0x00,
    0x00, 0x00, 0x01, 0x68, 0xce, 0x31, 0x12, 0x00, 0x00, 0x00, 0x01, 0x65, 0x88, 0x80, 0x20, 0x00,
};

static void test_factory_name(void)
{
    GstElement *e = make_dec();
    if (e)
        gst_object_unref(e);
}

static void test_md_property_names_present(void)
{
    GstElement *e = make_dec();
    if (!e)
        return;
    GObjectClass *klass = G_OBJECT_GET_CLASS(e);
    for (size_t i = 0; i < G_N_ELEMENTS(k_md_decoder_props); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, k_md_decoder_props[i]);
        CHECK(ps != NULL, k_md_decoder_props[i]);
    }
    for (size_t i = 0; i < G_N_ELEMENTS(k_extra_props); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, k_extra_props[i]);
        CHECK(ps != NULL, k_extra_props[i]);
    }
    gst_object_unref(e);
}

static void test_mapping_fixture_names_exist(void)
{
    GstElement *e = make_dec();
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
    GstElement *e = make_dec();
    if (!e)
        return;
    gint capture_io = -1, output_io = -1, memtype = -1, drop = -1, gpu = 99, extra = -1;
    gint skip = -1, dyn = -1;
    gboolean dpb = TRUE, sei = TRUE, errc = TRUE, ftype = TRUE, full = TRUE, maxp = TRUE;
    gboolean low = TRUE, mjpeg = TRUE, hw = FALSE;
    gchar *uuid = (gchar *)"x";
    g_object_get(
        e, "capture-io-mode", &capture_io, "output-io-mode", &output_io, "cudadec-memtype",
        &memtype, "disable-dpb", &dpb, "drop-frame-interval", &drop, "extract-sei-type5-data", &sei,
        "enable-error-check", &errc, "enable-frame-type-reporting", &ftype, "enable-full-frame",
        &full, "enable-max-performance", &maxp, "gpu-id", &gpu, "low-latency-mode", &low, "mjpeg",
        &mjpeg, "num-extra-surfaces", &extra, "skip-frames", &skip,
        "capture-buffer-dynamic-allocation", &dyn, "sei-uuid", &uuid, "hw-decode", &hw, NULL);
    CHECK(capture_io == 0, "capture-io-mode default 0");
    CHECK(output_io == 0, "output-io-mode default 0");
    CHECK(memtype == 2, "cudadec-memtype default 2 (unified)");
    CHECK(dpb == FALSE, "disable-dpb default false");
    CHECK(drop == 0, "drop-frame-interval default 0");
    CHECK(sei == FALSE, "extract-sei-type5-data default false");
    CHECK(errc == FALSE, "enable-error-check default false");
    CHECK(ftype == FALSE, "enable-frame-type-reporting default false");
    CHECK(full == FALSE, "enable-full-frame default false");
    CHECK(maxp == FALSE, "enable-max-performance default false");
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(low == FALSE, "low-latency-mode default false");
    CHECK(mjpeg == FALSE, "mjpeg default false");
    CHECK(extra == 0, "num-extra-surfaces default 0");
    CHECK(skip == 0, "skip-frames default 0 (decode_all)");
    CHECK(dyn == 0, "capture-buffer-dynamic-allocation default 0");
    CHECK(uuid == NULL, "sei-uuid default null");
    CHECK(hw == TRUE, "hw-decode default TRUE");
    g_free(uuid);
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_dec();
    if (!e)
        return;
    g_object_set(e, "capture-io-mode", 2, "capture-buffer-dynamic-allocation", 1, "cudadec-memtype",
                 0, "disable-dpb", TRUE, "drop-frame-interval", 5, "extract-sei-type5-data", TRUE,
                 "enable-error-check", TRUE, "enable-frame-type-reporting", TRUE,
                 "enable-full-frame", TRUE, "enable-max-performance", TRUE, "gpu-id", 1,
                 "low-latency-mode", TRUE, "mjpeg", TRUE, "num-extra-surfaces", 4, "output-io-mode",
                 2, "sei-uuid", "0123456789abcdef", "skip-frames", 2, "hw-decode", FALSE,
                 "va-memory", TRUE, NULL);
    gint capture_io = 0, dyn = 0, mem = -1, drop = 0, gpu = 0, extra = 0, output_io = 0, skip = -1;
    gboolean dpb = FALSE, sei = FALSE, errc = FALSE, ftype = FALSE, full = FALSE, maxp = FALSE;
    gboolean low = FALSE, mjpeg = FALSE, hw = TRUE, va_mem = FALSE;
    gchar *uuid = NULL;
    g_object_get(e, "capture-io-mode", &capture_io, "capture-buffer-dynamic-allocation", &dyn,
                 "cudadec-memtype", &mem, "disable-dpb", &dpb, "drop-frame-interval", &drop,
                 "extract-sei-type5-data", &sei, "enable-error-check", &errc,
                 "enable-frame-type-reporting", &ftype, "enable-full-frame", &full,
                 "enable-max-performance", &maxp, "gpu-id", &gpu, "low-latency-mode", &low, "mjpeg",
                 &mjpeg, "num-extra-surfaces", &extra, "output-io-mode", &output_io, "sei-uuid",
                 &uuid, "skip-frames", &skip, "hw-decode", &hw, "va-memory", &va_mem, NULL);
    CHECK(capture_io == 2, "capture-io-mode set 2 (mmap)");
    CHECK(dyn == 1, "capture-buffer-dynamic-allocation set 1");
    CHECK(mem == 0, "cudadec-memtype set 0 (device)");
    CHECK(dpb == TRUE, "disable-dpb set true");
    CHECK(drop == 5, "drop-frame-interval set 5");
    CHECK(sei == TRUE, "extract-sei-type5-data set true");
    CHECK(errc == TRUE, "enable-error-check set true");
    CHECK(ftype == TRUE, "enable-frame-type-reporting set true");
    CHECK(full == TRUE, "enable-full-frame set true");
    CHECK(maxp == TRUE, "enable-max-performance set true");
    CHECK(gpu == 1, "gpu-id set 1");
    CHECK(low == TRUE, "low-latency-mode set true");
    CHECK(mjpeg == TRUE, "mjpeg set true");
    CHECK(extra == 4, "num-extra-surfaces set 4");
    CHECK(output_io == 2, "output-io-mode set 2 (mmap)");
    CHECK(uuid && strcmp(uuid, "0123456789abcdef") == 0, "sei-uuid roundtrip");
    CHECK(skip == 2, "skip-frames set 2 (decode_key)");
    CHECK(hw == FALSE, "hw-decode set false");
    CHECK(va_mem == TRUE, "va-memory set true");
    g_free(uuid);
    gst_object_unref(e);
}

static void test_sink_caps_templates(void)
{
    GstElement *e = make_dec();
    if (!e)
        return;
    GstPad *sink = gst_element_get_static_pad(e, "sink");
    CHECK(sink != NULL, "sink pad");
    GstCaps *caps = gst_pad_get_pad_template_caps(sink);
    CHECK(caps != NULL, "sink template caps");
    static const char *encoded[] = {
        /* RTP depayloaders may not know dimensions until the decoder parses the bitstream. */
        "video/x-h264, stream-format=byte-stream, alignment=au",
        "video/x-h265, stream-format=byte-stream, alignment=au",
        "video/x-av1, alignment=frame",
        "image/jpeg",
        "video/x-mjpeg",
    };
    for (int i = 0; i < (int)G_N_ELEMENTS(encoded); i++) {
        GstCaps *one = gst_caps_from_string(encoded[i]);
        CHECK(gst_caps_can_intersect(caps, one), encoded[i]);
        if (i > 0) {
            const char *media = gst_structure_get_name(gst_caps_get_structure(one, 0));
            gboolean dimensionless = FALSE;
            for (guint j = 0; j < gst_caps_get_size(caps); j++) {
                const GstStructure *s = gst_caps_get_structure(caps, j);
                if (g_strcmp0(gst_structure_get_name(s), media) == 0 &&
                    !gst_structure_has_field(s, "width") && !gst_structure_has_field(s, "height"))
                    dimensionless = TRUE;
            }
            CHECK(dimensionless, "encoded sink caps do not require dimensions");
        }
        gst_caps_unref(one);
    }
    GstCaps *raw = gst_caps_from_string("video/x-raw, format=NV12, width=64, height=64");
    CHECK(!gst_caps_can_intersect(caps, raw), "sink not raw NV12");
    gst_caps_unref(raw);
    gst_caps_unref(caps);
    gst_object_unref(sink);
    gst_object_unref(e);
}

static void test_src_caps_nv12(void)
{
    GstElement *e = make_dec();
    if (!e)
        return;
    GstPad *src = gst_element_get_static_pad(e, "src");
    CHECK(src != NULL, "src pad");
    GstCaps *caps = gst_pad_get_pad_template_caps(src);
    GstCaps *nv12 = gst_caps_from_string("video/x-raw, format=NV12, width=64, height=64");
    GstCaps *nvmm =
        gst_caps_from_string("video/x-raw(memory:NVMM), format=NV12, width=64, height=64");
    GstCaps *p010 =
        gst_caps_from_string("video/x-raw(memory:VAMemory), format=P010_10LE, width=64, height=64");
    GstCaps *p012 =
        gst_caps_from_string("video/x-raw(memory:VAMemory), format=P012_LE, width=64, height=64");
    GstCaps *h264 = gst_caps_from_string("video/x-h264, stream-format=byte-stream");
    CHECK(gst_caps_can_intersect(caps, nv12), "src NV12");
    CHECK(gst_caps_can_intersect(caps, nvmm),
          "src NVMM negotiation for DeepStream decodebin probes");
    CHECK(gst_caps_can_intersect(caps, p010), "src H.265 10-bit VA output");
    CHECK(gst_caps_can_intersect(caps, p012), "src H.265 12-bit VA output");
    CHECK(!gst_caps_can_intersect(caps, h264), "src not coded");
    gst_caps_unref(nv12);
    gst_caps_unref(nvmm);
    gst_caps_unref(p010);
    gst_caps_unref(p012);
    gst_caps_unref(h264);
    gst_caps_unref(caps);
    gst_object_unref(src);
    gst_object_unref(e);
}

static void wait_eos(GstElement *pipe, const char *label, GstClockTime timeout)
{
    GstBus *bus = gst_element_get_bus(pipe);
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "set PLAYING");
    GstMessage *msg = gst_bus_timed_pop_filtered(bus, timeout, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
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
}

static void push_dummy_aus(GstElement *src, guint n)
{
    for (guint i = 0; i < n; i++) {
        GstBuffer *buf = gst_buffer_new_memdup(k_h264_au, sizeof(k_h264_au));
        GST_BUFFER_PTS(buf) = i * (GST_SECOND / 30);
        GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
        GstFlowReturn ret = GST_FLOW_OK;
        g_signal_emit_by_name(src, "push-buffer", buf, &ret);
        gst_buffer_unref(buf);
        CHECK(ret == GST_FLOW_OK, "push-buffer");
    }
    GstFlowReturn eret = GST_FLOW_OK;
    g_signal_emit_by_name(src, "end-of-stream", &eret);
    CHECK(eret == GST_FLOW_OK, "appsrc EOS");
}

static guint factory_rank(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return GST_RANK_NONE;
    guint rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f));
    gst_object_unref(f);
    return rank;
}

static void set_factory_rank(const char *name, guint rank)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return;
    gst_plugin_feature_set_rank(GST_PLUGIN_FEATURE(f), rank);
    gst_object_unref(f);
}

static void test_dummy_nv12_negotiates(void)
{
    /*
     * Dummy AU is not a valid bitstream. Demote real H.264 decoders so this
     * path exercises the dummy backend (CPU CI has none; this box has VA).
     */
    guint r_va = factory_rank("vah264dec");
    guint r_av = factory_rank("avdec_h264");
    guint r_oh = factory_rank("openh264dec");
    set_factory_rank("vah264dec", GST_RANK_NONE);
    set_factory_rank("avdec_h264", GST_RANK_NONE);
    set_factory_rank("openh264dec", GST_RANK_NONE);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(
        "appsrc name=src format=time is-live=false "
        "caps=video/x-h264,stream-format=byte-stream,alignment=au,width=32,height=32,framerate=30/"
        "1 "
        "! nvv4l2decoder ! fakesink sync=false",
        &err);
    CHECK(pipe != NULL, "dummy parse");
    if (!pipe) {
        if (err) {
            fprintf(stderr, "parse dummy: %s\n", err->message);
            g_error_free(err);
        }
        goto restore_ranks;
    }
    GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    CHECK(src != NULL, "appsrc");
    GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    CHECK(sr != GST_STATE_CHANGE_FAILURE, "dummy PLAYING");
    if (src)
        push_dummy_aus(src, 2);
    GstBus *bus = gst_element_get_bus(pipe);
    GstMessage *msg =
        gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "dummy EOS");
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (src)
        gst_object_unref(src);
    gst_object_unref(pipe);
restore_ranks:
    set_factory_rank("vah264dec", r_va);
    set_factory_rank("avdec_h264", r_av);
    set_factory_rank("openh264dec", r_oh);
}

static void test_real_decode_or_skip(void)
{
    gboolean have_dec =
        have_factory("vah264dec") || have_factory("avdec_h264") || have_factory("openh264dec");
    if (!have_factory("x264enc") || !have_dec) {
        printf("SKIP decode of a real frame: need x264enc and vah264dec/avdec_h264\n");
        return;
    }
    const char *parse = have_factory("h264parse") ? "h264parse ! " : "";
    gchar *desc = g_strdup_printf(
        "videotestsrc num-buffers=5 ! "
        "video/x-raw,format=I420,width=64,height=64,framerate=30/1 ! "
        "x264enc tune=zerolatency speed-preset=ultrafast byte-stream=true bframes=0 "
        "key-int-max=15 ! video/x-h264,stream-format=byte-stream ! %s"
        "nvv4l2decoder ! fakesink sync=false",
        parse);
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "real decode parse");
    if (!pipe) {
        if (err) {
            fprintf(stderr, "parse real: %s\n", err->message);
            g_error_free(err);
        }
        return;
    }
    wait_eos(pipe, "real decode", 15 * GST_SECOND);
    gst_object_unref(pipe);
}

static GstPadProbeReturn count_decoded_frame(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        (*(guint *)user)++;
    return GST_PAD_PROBE_OK;
}

typedef struct {
    GstElement *decoder;
    guint count;
} DynamicSkipCtx;

static GstPadProbeReturn count_and_switch_to_keys(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    DynamicSkipCtx *ctx = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        ctx->count++;
        if (ctx->count == 6)
            g_object_set(ctx->decoder, "skip-frames", 2, NULL);
    }
    return GST_PAD_PROBE_OK;
}

/* DS skip-frames=2 decodes only key pictures. Compare the same real GOP with
 * decode_all so the test checks delivered frames, not a child property value. */
static guint run_sw_h264_gop(gint skip, gint drop_interval, gboolean byte_stream,
                             gboolean switch_to_keys)
{
    GError *err = NULL;
    gchar *desc = g_strdup_printf(
        "videotestsrc num-buffers=12 ! "
        "video/x-raw,format=I420,width=64,height=64,framerate=30/1 ! "
        "x264enc tune=zerolatency speed-preset=ultrafast byte-stream=%s bframes=0 "
        "key-int-max=3 ! h264parse ! video/x-h264,stream-format=%s,alignment=au ! "
        "nvv4l2decoder name=dec hw-decode=false skip-frames=%d drop-frame-interval=%d "
        "! fakesink name=sink sync=false",
        byte_stream ? "true" : "false", byte_stream ? "byte-stream" : "avc", skip, drop_interval);
    GstElement *pipe = gst_parse_launch(desc, &err);
    GstElement *sink = pipe ? gst_bin_get_by_name(GST_BIN(pipe), "sink") : NULL;
    GstElement *decoder = pipe ? gst_bin_get_by_name(GST_BIN(pipe), "dec") : NULL;
    GstPad *pad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    guint count = 0;
    DynamicSkipCtx dynamic = {decoder, 0};
    g_free(desc);
    CHECK(pipe != NULL && err == NULL && pad != NULL, "software GOP pipeline");
    if (pad)
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER,
                          switch_to_keys ? count_and_switch_to_keys : count_decoded_frame,
                          switch_to_keys ? (gpointer)&dynamic : (gpointer)&count, NULL);
    if (pipe)
        wait_eos(pipe, "software GOP", 15 * GST_SECOND);
    if (pad)
        gst_object_unref(pad);
    if (sink)
        gst_object_unref(sink);
    if (decoder)
        gst_object_unref(decoder);
    if (pipe)
        gst_object_unref(pipe);
    g_clear_error(&err);
    return switch_to_keys ? dynamic.count : count;
}

static void test_sw_skip_key_frames(void)
{
    if (!have_factory("avdec_h264") || !have_factory("x264enc") || !have_factory("h264parse")) {
        printf("SKIP software keyframe test needs avdec_h264/x264enc/h264parse\n");
        return;
    }
    guint all = run_sw_h264_gop(0, 0, FALSE, FALSE);
    guint keys = run_sw_h264_gop(2, 0, FALSE, FALSE);
    guint every_third = run_sw_h264_gop(0, 3, FALSE, FALSE);
    guint byte_stream_keys = run_sw_h264_gop(2, 0, TRUE, FALSE);
    guint dynamic_keys = run_sw_h264_gop(0, 0, TRUE, TRUE);
    printf("software GOP all=%u keys=%u byte-stream-keys=%u dynamic=%u third=%u\n", all, keys,
           byte_stream_keys, dynamic_keys, every_third);
    CHECK(all == 12, "decode_all emits every input picture");
    CHECK(keys > 0 && keys < all, "decode_key emits only key pictures");
    CHECK(byte_stream_keys > 0 && byte_stream_keys < all,
          "decode_key also works for H.264 byte streams");
    CHECK(dynamic_keys >= 6 && dynamic_keys < all,
          "changing skip-frames after startup drops later non-key pictures");
    CHECK(every_third == 4, "drop-frame-interval=3 emits every third picture");
    if (have_factory("openh264dec")) {
        guint av_rank = factory_rank("avdec_h264");
        set_factory_rank("avdec_h264", GST_RANK_NONE);
        guint openh264_keys = run_sw_h264_gop(2, 0, TRUE, FALSE);
        set_factory_rank("avdec_h264", av_rank);
        CHECK(openh264_keys > 0 && openh264_keys < all,
              "decode_key works with OpenH264 when libav is unavailable");
    }
}

/* Simulate a VA factory that is registered but cannot open a decode device. */
typedef struct {
    GstElement parent;
} GstFailingVaDec;
typedef struct {
    GstElementClass parent_class;
} GstFailingVaDecClass;
G_DEFINE_TYPE(GstFailingVaDec, gst_failing_va_dec, GST_TYPE_ELEMENT);

static GstStaticPadTemplate failing_va_sink =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-h264"));
static GstStaticPadTemplate failing_va_src =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-raw"));

static GstStateChangeReturn failing_va_change_state(GstElement *element, GstStateChange transition)
{
    if (transition == GST_STATE_CHANGE_READY_TO_PAUSED)
        return GST_STATE_CHANGE_FAILURE;
    return GST_ELEMENT_CLASS(gst_failing_va_dec_parent_class)->change_state(element, transition);
}

static void gst_failing_va_dec_class_init(GstFailingVaDecClass *klass)
{
    GstElementClass *e = GST_ELEMENT_CLASS(klass);
    e->change_state = failing_va_change_state;
    gst_element_class_set_static_metadata(e, "VA startup failure fixture", "Codec/Decoder/Video",
                                          "Decoder that cannot start", "mainstream tests");
    gst_element_class_add_static_pad_template(e, &failing_va_sink);
    gst_element_class_add_static_pad_template(e, &failing_va_src);
}

static void gst_failing_va_dec_init(GstFailingVaDec *self)
{
    gst_element_add_pad(GST_ELEMENT(self),
                        gst_pad_new_from_static_template(&failing_va_sink, "sink"));
    gst_element_add_pad(GST_ELEMENT(self),
                        gst_pad_new_from_static_template(&failing_va_src, "src"));
}

static GstPadProbeReturn count_output(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        (*(guint *)user)++;
    return GST_PAD_PROBE_OK;
}

static void test_va_start_failure_falls_back_to_host(void)
{
    GError *err = NULL;
    GstElement *pipe, *dec, *inner, *sink;
    GstElementFactory *factory;
    GstPad *sinkpad;
    GstBus *bus;
    GstMessage *msg;
    guint nbuf = 0;
    const char *name;

    if (have_factory("vah264dec") || !have_factory("x264enc") || !have_factory("h264parse") ||
        !have_factory("avdec_h264")) {
        printf("SKIP VA startup fallback fixture: need x264enc/h264parse/avdec_h264 and no real "
               "vah264dec\n");
        return;
    }
    CHECK(gst_element_register(NULL, "vah264dec", GST_RANK_PRIMARY + 10,
                               gst_failing_va_dec_get_type()),
          "register failing VA decoder");
    pipe = gst_parse_launch("videotestsrc num-buffers=3 ! "
                            "video/x-raw,format=I420,width=64,height=64,framerate=30/1 ! "
                            "x264enc tune=zerolatency speed-preset=ultrafast byte-stream=true "
                            "bframes=0 ! h264parse ! "
                            "nvv4l2decoder name=dec ! fakesink name=sink sync=false",
                            &err);
    CHECK(pipe != NULL && err == NULL, "VA startup fallback parse");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    dec = gst_bin_get_by_name(GST_BIN(pipe), "dec");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    sinkpad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_output, &nbuf, NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "VA startup fallback PLAYING");
    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL VA startup fallback: %s (%s)\n", e ? e->message : "?",
                dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "VA startup fallback EOS");
        CHECK(nbuf == 3, "VA startup fallback delivers decoded frames");
    }
    inner = gst_bin_get_by_name(GST_BIN(dec), "dec");
    factory = inner ? gst_element_get_factory(inner) : NULL;
    name = factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : "";
    CHECK(g_strcmp0(name, "avdec_h264") == 0, "failed VA backend replaced by avdec_h264");
    if (inner)
        gst_object_unref(inner);
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(sinkpad);
    gst_object_unref(sink);
    gst_object_unref(dec);
    gst_object_unref(pipe);
    g_clear_error(&err);
}

static void test_src_caps_query_va_preference(void)
{
    GstElement *e = make_dec();
    if (!e)
        return;
    GstPad *src = gst_element_get_static_pad(e, "src");
    CHECK(src != NULL, "src pad for caps query");
    if (src) {
        /* When downstream asks for VA/DMABuf memory, VAMemory is ordered first,
         * then DMABuf, then host raw. */
        GstCaps *filter = gst_caps_from_string("video/x-raw, format=NV12; "
                                               "video/x-raw(memory:DMABuf), format=NV12; "
                                               "video/x-raw(memory:VAMemory), format=NV12");
        GstCaps *res = gst_pad_query_caps(src, filter);
        CHECK(res != NULL && gst_caps_get_size(res) >= 3, "filtered VA caps query returns >=3");
        if (res && gst_caps_get_size(res) >= 3) {
            GstCapsFeatures *f0 = gst_caps_get_features(res, 0);
            GstCapsFeatures *f1 = gst_caps_get_features(res, 1);
            CHECK(f0 && gst_caps_features_contains(f0, "memory:VAMemory"),
                  "VA caps query prefers VAMemory first");
            CHECK(f1 && gst_caps_features_contains(f1, "memory:DMABuf"),
                  "VA caps query orders DMABuf second");
        }
        if (res)
            gst_caps_unref(res);
        gst_caps_unref(filter);

        /* Unfiltered query still succeeds without forcing VA. */
        res = gst_pad_query_caps(src, NULL);
        CHECK(res != NULL && !gst_caps_is_empty(res), "unfiltered src caps query non-empty");
        if (res)
            gst_caps_unref(res);
        gst_object_unref(src);
    }
    gst_object_unref(e);
}

static void test_dummy_defaults_and_flush(void)
{
    guint r_va = factory_rank("vah264dec");
    guint r_av = factory_rank("avdec_h264");
    guint r_oh = factory_rank("openh264dec");
    set_factory_rank("vah264dec", GST_RANK_NONE);
    set_factory_rank("avdec_h264", GST_RANK_NONE);
    set_factory_rank("openh264dec", GST_RANK_NONE);

    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(
        "appsrc name=src format=time is-live=false "
        "caps=video/x-h264,stream-format=byte-stream,alignment=au "
        "! nvv4l2decoder name=dec drop-frame-interval=2 ! fakesink name=sink sync=false",
        &err);
    CHECK(pipe != NULL && err == NULL, "dummy dimensionless parse");
    if (pipe) {
        GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "src");
        GstElement *dec = gst_bin_get_by_name(GST_BIN(pipe), "dec");
        GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
        GstPad *sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
        GstPad *dec_sink = dec ? gst_element_get_static_pad(dec, "sink") : NULL;
        guint nbuf = 0;
        if (sinkpad)
            gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_output, &nbuf, NULL);
        CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
              "dummy dimensionless PLAYING");
        /* Push 2 buffers, flush to reset frame_count, then push 2 more + EOS. */
        if (src) {
            for (guint i = 0; i < 2; i++) {
                GstBuffer *buf = gst_buffer_new_memdup(k_h264_au, sizeof(k_h264_au));
                GST_BUFFER_PTS(buf) = i * (GST_SECOND / 30);
                GstFlowReturn ret = GST_FLOW_OK;
                g_signal_emit_by_name(src, "push-buffer", buf, &ret);
                gst_buffer_unref(buf);
            }
            if (dec_sink) {
                gst_pad_send_event(dec_sink, gst_event_new_flush_start());
                gst_pad_send_event(dec_sink, gst_event_new_flush_stop(TRUE));
            }
            push_dummy_aus(src, 2);
        }
        GstBus *bus = gst_element_get_bus(pipe);
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 8 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "dummy dimensionless EOS");
        CHECK(nbuf >= 1, "dummy dimensionless delivered frames");
        if (msg)
            gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        if (dec_sink)
            gst_object_unref(dec_sink);
        if (sinkpad)
            gst_object_unref(sinkpad);
        if (sink)
            gst_object_unref(sink);
        if (dec)
            gst_object_unref(dec);
        if (src)
            gst_object_unref(src);
        gst_object_unref(pipe);
    }
    g_clear_error(&err);
    set_factory_rank("vah264dec", r_va);
    set_factory_rank("avdec_h264", r_av);
    set_factory_rank("openh264dec", r_oh);
}

static void test_sw_codecs_and_runtime_props(void)
{
    /* Software JPEG decode exercises pick_sw_decoder_factory(image/jpeg) + live prop updates. */
    if (have_factory("jpegenc") && (have_factory("jpegdec") || have_factory("avdec_mjpeg"))) {
        GError *err = NULL;
        GstElement *pipe = gst_parse_launch(
            "videotestsrc num-buffers=4 ! "
            "video/x-raw,format=I420,width=64,height=64,framerate=30/1 "
            "! jpegenc ! nvv4l2decoder name=dec hw-decode=false ! fakesink name=sink sync=false",
            &err);
        CHECK(pipe != NULL && err == NULL, "SW JPEG pipeline");
        if (pipe) {
            GstElement *dec = gst_bin_get_by_name(GST_BIN(pipe), "dec");
            GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
            GstPad *sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
            guint nbuf = 0;
            if (sinkpad)
                gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_output, &nbuf, NULL);
            wait_eos(pipe, "SW JPEG decode", 15 * GST_SECOND);
            CHECK(nbuf == 4, "SW JPEG decoded 4 frames");
            if (sinkpad)
                gst_object_unref(sinkpad);
            if (sink)
                gst_object_unref(sink);
            if (dec)
                gst_object_unref(dec);
            gst_object_unref(pipe);
        }
        g_clear_error(&err);
    }

    /* Live update of enable-error-check and low-latency-mode while built, plus skip-frames=1. */
    if (have_factory("avdec_h264") && have_factory("x264enc") && have_factory("h264parse")) {
        GError *err = NULL;
        GstElement *pipe = gst_parse_launch(
            "videotestsrc num-buffers=6 ! "
            "video/x-raw,format=I420,width=64,height=64,framerate=30/1 "
            "! x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=3 "
            "! h264parse ! nvv4l2decoder name=dec hw-decode=false skip-frames=1 "
            "! fakesink sync=false",
            &err);
        CHECK(pipe != NULL && err == NULL, "SW runtime props pipeline");
        if (pipe) {
            GstElement *dec = gst_bin_get_by_name(GST_BIN(pipe), "dec");
            GstBus *bus = gst_element_get_bus(pipe);
            CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                  "SW runtime props PLAYING");
            if (dec) {
                g_object_set(dec, "enable-error-check", TRUE, "low-latency-mode", TRUE, NULL);
            }
            GstMessage *msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND,
                                                         GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
            CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "SW runtime props EOS");
            if (msg)
                gst_message_unref(msg);
            gst_element_set_state(pipe, GST_STATE_NULL);
            gst_object_unref(bus);
            if (dec)
                gst_object_unref(dec);
            gst_object_unref(pipe);
        }
        g_clear_error(&err);
    }

    /* Software H.265 and AV1 selection paths (via caps negotiation into avdec_h265 / avdec_av1
     * or dummy fallback). */
    static const char *extra_caps[] = {
        "video/x-h265,stream-format=byte-stream,alignment=au,width=64,height=64",
        "video/x-av1,alignment=frame,width=64,height=64",
    };
    for (size_t i = 0; i < G_N_ELEMENTS(extra_caps); i++) {
        GError *err = NULL;
        gchar *desc = g_strdup_printf("appsrc name=src format=time caps=%s ! "
                                      "nvv4l2decoder hw-decode=false ! fakesink sync=false",
                                      extra_caps[i]);
        GstElement *pipe = gst_parse_launch(desc, &err);
        g_free(desc);
        if (pipe) {
            GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "src");
            gst_element_set_state(pipe, GST_STATE_PLAYING);
            if (src) {
                GstFlowReturn ret = GST_FLOW_OK;
                g_signal_emit_by_name(src, "end-of-stream", &ret);
                gst_object_unref(src);
            }
            GstBus *bus = gst_element_get_bus(pipe);
            GstMessage *msg = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND,
                                                         GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
            if (msg)
                gst_message_unref(msg);
            gst_element_set_state(pipe, GST_STATE_NULL);
            gst_object_unref(bus);
            gst_object_unref(pipe);
        }
        g_clear_error(&err);
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_v4l2_dec_register(NULL), "register");
    test_factory_name();
    test_md_property_names_present();
    test_mapping_fixture_names_exist();
    test_property_defaults();
    test_property_roundtrip();
    test_sink_caps_templates();
    test_src_caps_nv12();
    test_src_caps_query_va_preference();
    test_dummy_nv12_negotiates();
    test_dummy_defaults_and_flush();
    test_real_decode_or_skip();
    test_sw_skip_key_frames();
    test_sw_codecs_and_runtime_props();
    test_va_start_failure_falls_back_to_host();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvv4l2dec: all checks passed\n");
    return 0;
}
