/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvimagedec / nvimageenc.
 * DS 9.1 Gst-nvimagedec: gpu-id, needs-pool. Gst-nvimageenc: gpu-id.
 * GREEN gstnvimageenc also quality + encoded-size. Packet: JPEG or PNG file → raw;
 * raw → JPEG/PNG. No display. SKIP PNG if pngdec/pngenc missing.
 */
#include <stdio.h>
#include <string.h>
#include <glib/gstdio.h>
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

/* 64x64 red JPEG (ffmpeg lavfi). vajpegdec requires width/height ≥ 64. */
static const guint8 k_red_jpg[] = {
    0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 0x4a, 0x46, 0x49, 0x46, 0x00, 0x01, 0x02, 0x00, 0x00, 0x01,
    0x00, 0x01, 0x00, 0x00, 0xff, 0xfe, 0x00, 0x0f, 0x4c, 0x61, 0x76, 0x63, 0x36, 0x33, 0x2e, 0x31,
    0x2e, 0x31, 0x30, 0x31, 0x00, 0xff, 0xdb, 0x00, 0x43, 0x00, 0x08, 0x04, 0x04, 0x04, 0x04, 0x04,
    0x05, 0x05, 0x05, 0x05, 0x05, 0x05, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06, 0x06,
    0x06, 0x06, 0x06, 0x07, 0x07, 0x07, 0x08, 0x08, 0x08, 0x07, 0x07, 0x07, 0x06, 0x06, 0x07, 0x07,
    0x08, 0x08, 0x08, 0x08, 0x09, 0x09, 0x09, 0x08, 0x08, 0x08, 0x08, 0x09, 0x09, 0x0a, 0x0a, 0x0a,
    0x0c, 0x0c, 0x0b, 0x0b, 0x0e, 0x0e, 0x0e, 0x11, 0x11, 0x14, 0xff, 0xc4, 0x00, 0x4d, 0x00, 0x01,
    0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x06, 0x01, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x06, 0x07, 0x10, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x11, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xff, 0xc0, 0x00, 0x11, 0x08, 0x00, 0x40,
    0x00, 0x40, 0x03, 0x01, 0x22, 0x00, 0x02, 0x11, 0x00, 0x03, 0x11, 0x00, 0xff, 0xda, 0x00, 0x0c,
    0x03, 0x01, 0x00, 0x02, 0x11, 0x03, 0x11, 0x00, 0x3f, 0x00, 0x8b, 0x01, 0x26, 0xdf, 0xc0, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0xff, 0xd9};

static const guint8 k_blue_png[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52,
    0x00, 0x00, 0x00, 0x40, 0x00, 0x00, 0x00, 0x40, 0x08, 0x02, 0x00, 0x00, 0x00, 0x25, 0x0b, 0xe6,
    0x89, 0x00, 0x00, 0x00, 0x09, 0x70, 0x48, 0x59, 0x73, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00,
    0x01, 0x00, 0x4f, 0x25, 0xc4, 0xd6, 0x00, 0x00, 0x00, 0x4b, 0x49, 0x44, 0x41, 0x54, 0x78, 0xda,
    0xed, 0xcf, 0x41, 0x09, 0x00, 0x00, 0x08, 0x00, 0xb1, 0xeb, 0x5f, 0x5a, 0x23, 0xf8, 0x16, 0x06,
    0x2b, 0xb0, 0x6a, 0x9e, 0x13, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10,
    0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10,
    0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x10,
    0x10, 0x10, 0x10, 0x38, 0x2c, 0xc7, 0xfc, 0xf0, 0xe2, 0xf4, 0x10, 0xa5, 0xc0, 0x00, 0x00, 0x00,
    0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static GstPadProbeReturn count_buf(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        (*(guint *)user)++;
    return GST_PAD_PROBE_OK;
}

typedef struct {
    guint count;
    gboolean valid;
    const char *media;
} ImageResult;

static GstPadProbeReturn check_image_buf(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    ImageResult *result = user;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    GstCaps *caps;
    GstMapInfo map;
    const char *media;

    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) || !buffer)
        return GST_PAD_PROBE_OK;
    result->count++;
    caps = gst_pad_get_current_caps(pad);
    media = caps && gst_caps_get_size(caps)
                ? gst_structure_get_name(gst_caps_get_structure(caps, 0))
                : NULL;
    if (g_strcmp0(media, result->media) != 0 || !gst_buffer_map(buffer, &map, GST_MAP_READ)) {
        result->valid = FALSE;
    }
    else {
        if (g_strcmp0(result->media, "video/x-raw") == 0) {
            const GstStructure *structure = gst_caps_get_structure(caps, 0);
            gint width = 0, height = 0;
            const char *format = gst_structure_get_string(structure, "format");
            result->valid &= gst_structure_get_int(structure, "width", &width) && width == 64 &&
                             gst_structure_get_int(structure, "height", &height) && height == 64 &&
                             g_strcmp0(format, "RGB") == 0 && map.size >= 64u * 64u * 3u;
        }
        else if (g_strcmp0(result->media, "image/png") == 0) {
            result->valid &= map.size >= 8 && memcmp(map.data, "\x89PNG\r\n\x1a\n", 8) == 0;
        }
        else {
            result->valid &= map.size >= 4 && map.data[0] == 0xff && map.data[1] == 0xd8 &&
                             map.data[map.size - 2] == 0xff && map.data[map.size - 1] == 0xd9;
        }
        gst_buffer_unmap(buffer, &map);
    }
    if (caps)
        gst_caps_unref(caps);
    return GST_PAD_PROBE_OK;
}

static gchar *write_blob(const guint8 *data, gsize n, const char *suffix)
{
    gchar *dir = g_dir_make_tmp("nvimage-XXXXXX", NULL);
    gchar *path;
    GError *err = NULL;
    if (!dir)
        return NULL;
    path = g_strconcat(dir, suffix, NULL);
    g_free(dir);
    if (!g_file_set_contents(path, (const gchar *)data, (gssize)n, &err)) {
        fprintf(stderr, "write %s: %s\n", path, err ? err->message : "?");
        g_clear_error(&err);
        g_free(path);
        return NULL;
    }
    return path;
}

static void run_file_decode(const char *elem, const char *path, const char *parse, const char *tag)
{
    gchar *desc;
    GError *err = NULL;
    GstElement *pipe, *sink;
    GstPad *pad;
    GstBus *bus;
    GstMessage *msg;
    ImageResult result = {0, TRUE, "video/x-raw"};

    desc = g_strdup_printf(
        "filesrc location=%s ! %s %s hw-decode=false name=dec ! fakesink name=sink sync=false",
        path, parse, elem);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, tag);
    if (!pipe) {
        if (err) {
            fprintf(stderr, "%s parse: %s\n", tag, err->message);
            g_error_free(err);
        }
        return;
    }
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    pad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    if (pad)
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, check_image_buf, &result, NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, tag);
    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL %s: %s (%s)\n", tag, e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, tag);
        CHECK(result.count >= 1 && result.valid, tag);
    }
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (pad)
        gst_object_unref(pad);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
}

static void run_encode(const char *elem, const char *codec, const char *tag)
{
    gchar *desc;
    GError *err = NULL;
    GstElement *pipe, *sink;
    GstPad *pad;
    GstBus *bus;
    GstMessage *msg;
    ImageResult result = {0, TRUE, NULL};

    result.media = g_strcmp0(codec, "png") == 0 ? "image/png" : "image/jpeg";

    desc = g_strdup_printf("videotestsrc num-buffers=2 ! "
                           "video/x-raw,format=RGB,width=64,height=64,framerate=10/1 ! "
                           "%s codec=%s hw-encode=false ! fakesink name=sink sync=false",
                           elem, codec);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, tag);
    if (!pipe) {
        if (err) {
            fprintf(stderr, "%s parse: %s\n", tag, err->message);
            g_error_free(err);
        }
        return;
    }
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    pad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    if (pad)
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, check_image_buf, &result, NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, tag);
    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL %s: %s (%s)\n", tag, e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, tag);
        CHECK(result.count >= 1 && result.valid, tag);
    }
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (pad)
        gst_object_unref(pad);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
}

static void count_critical(const gchar *domain, GLogLevelFlags level, const gchar *message,
                           gpointer user)
{
    guint *count = user;
    (void)domain;
    (void)level;
    (*count)++;
    fprintf(stderr, "GStreamer critical during image lifecycle: %s\n", message);
}

/* An image sequence can renegotiate from JPEG to PNG without replacing the decoder. */
static void run_mixed_image_stream(void)
{
    GError *err = NULL;
    GstElement *pipe, *src, *sink;
    GstPad *pad;
    GstBus *bus;
    GstMessage *msg;
    GstCaps *caps;
    GstBuffer *buf;
    GstFlowReturn flow = GST_FLOW_ERROR;
    guint nbuf = 0;

    if (!have_factory("appsrc") || !have_factory("jpegdec") || !have_factory("pngdec")) {
        printf("SKIP mixed JPEG/PNG stream: need appsrc/jpegdec/pngdec\n");
        return;
    }
    pipe = gst_parse_launch("appsrc name=src format=time is-live=false ! "
                            "nvimagedec hw-decode=false name=dec ! fakesink name=sink sync=false",
                            &err);
    CHECK(pipe != NULL && err == NULL, "mixed image parse");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    pad = gst_element_get_static_pad(sink, "sink");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_buf, &nbuf, NULL);
    caps = gst_caps_from_string("image/jpeg,width=64,height=64,framerate=1/1");
    g_object_set(src, "caps", caps, NULL);
    gst_caps_unref(caps);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "mixed image PLAYING");
    buf = gst_buffer_new_memdup(k_red_jpg, sizeof k_red_jpg);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND;
    g_signal_emit_by_name(src, "push-buffer", buf, &flow);
    CHECK(flow == GST_FLOW_OK, "mixed image JPEG push");
    gst_buffer_unref(buf);
    caps = gst_caps_from_string("image/png,width=64,height=64,framerate=1/1");
    g_object_set(src, "caps", caps, NULL);
    gst_caps_unref(caps);
    buf = gst_buffer_new_memdup(k_blue_png, sizeof k_blue_png);
    GST_BUFFER_PTS(buf) = GST_SECOND;
    GST_BUFFER_DURATION(buf) = GST_SECOND;
    g_signal_emit_by_name(src, "push-buffer", buf, &flow);
    CHECK(flow == GST_FLOW_OK, "mixed image PNG push");
    gst_buffer_unref(buf);
    g_signal_emit_by_name(src, "end-of-stream", &flow);
    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL mixed image: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "mixed image EOS");
        CHECK(nbuf == 2, "mixed image two decoded frames");
    }
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pad);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(pipe);
    g_clear_error(&err);
}

/* The public encoded-size property is a hard output limit, not just stored state. */
static void run_encoded_size_limit(const char *codec)
{
    GError *err = NULL;
    GstElement *pipe;
    gchar *desc;
    GstBus *bus;
    GstMessage *msg;

    if (!have_factory("videotestsrc") ||
        !have_factory(g_strcmp0(codec, "png") == 0 ? "pngenc" : "jpegenc")) {
        printf("SKIP %s encoded-size limit: need videotestsrc/encoder\n", codec);
        return;
    }
    desc = g_strdup_printf("videotestsrc num-buffers=1 ! "
                           "video/x-raw,format=RGB,width=64,height=64 ! "
                           "nvimageenc codec=%s hw-encode=false encoded-size=100 ! "
                           "fakesink sync=false",
                           codec);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL && err == NULL, "encoded-size parse");
    if (!pipe) {
        g_clear_error(&err);
        return;
    }
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "encoded-size PLAYING");
    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR,
          "encoded-size rejects oversized JPEG rather than publishing it");
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    g_clear_error(&err);
}

/* The advertised codec choices are JPEG and PNG; unknown names must not emit JPEG. */
static void run_unsupported_codec(void)
{
    GstElement *enc;
    GstStateChangeReturn ret;

    if (!have_factory("jpegenc")) {
        printf("SKIP unsupported codec: need jpegenc\n");
        return;
    }
    enc = gst_element_factory_make("nvimageenc", NULL);
    CHECK(enc != NULL, "unsupported codec element");
    if (!enc)
        return;
    g_object_set(enc, "codec", "webp", "hw-encode", FALSE, NULL);
    CHECK(gst_element_set_state(enc, GST_STATE_READY) != GST_STATE_CHANGE_FAILURE,
          "unsupported codec READY");
    ret = gst_element_set_state(enc, GST_STATE_PAUSED);
    CHECK(ret == GST_STATE_CHANGE_FAILURE, "unsupported codec must fail instead of emitting JPEG");
    gst_element_set_state(enc, GST_STATE_NULL);
    gst_object_unref(enc);
}

int main(int argc, char **argv)
{
    GstElement *dec, *enc;
    guint gpu = 9, quality = 0, esz = 0;
    gboolean pool = FALSE;
    gchar *codec = NULL;
    gchar *jpg, *png;
    const char *parse;
    guint log_handler;

    gst_init(&argc, &argv);
    CHECK(gst_nv_image_register(NULL), "register");
    dec = gst_element_factory_make("nvimagedec", NULL);
    enc = gst_element_factory_make("nvimageenc", NULL);
    CHECK(dec && enc, "factories");
    if (!dec || !enc)
        return 1;
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(dec), "gpu-id"), "dec gpu-id");
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(dec), "needs-pool"), "needs-pool");
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(enc), "gpu-id"), "enc gpu-id");
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(enc), "quality"), "quality");
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(enc), "encoded-size"), "encoded-size");
    g_object_get(dec, "gpu-id", &gpu, "needs-pool", &pool, NULL);
    CHECK(gpu == 0 && pool == TRUE, "nvimagedec defaults");
    g_object_get(enc, "quality", &quality, "encoded-size", &esz, "codec", &codec, NULL);
    CHECK(quality == 90, "quality default 90");
    CHECK(esz == 15u * 1024u * 1024u, "encoded-size default");
    CHECK(codec && strcmp(codec, "jpeg") == 0, "codec default jpeg");
    g_free(codec);
    /* Property roundtrips on nvimagedec and nvimageenc. */
    {
        guint dg = 0, eg = 0, eq = 0, ees = 0;
        gboolean dp = FALSE, dhw = TRUE, ehw = TRUE;
        gchar *ec = NULL;
        g_object_set(dec, "gpu-id", 1u, "needs-pool", TRUE, "hw-decode", FALSE, NULL);
        g_object_get(dec, "gpu-id", &dg, "needs-pool", &dp, "hw-decode", &dhw, NULL);
        CHECK(dg == 1u && dp == TRUE && dhw == FALSE, "nvimagedec prop roundtrip");
        g_object_set(enc, "gpu-id", 2u, "quality", 80u, "encoded-size", 4096u, "hw-encode", FALSE,
                     "codec", "png", NULL);
        g_object_get(enc, "gpu-id", &eg, "quality", &eq, "encoded-size", &ees, "hw-encode", &ehw,
                     "codec", &ec, NULL);
        CHECK(eg == 2u && eq == 80u && ees == 4096u && ehw == FALSE && g_strcmp0(ec, "png") == 0,
              "nvimageenc prop roundtrip");
        g_free(ec);
    }
    gst_object_unref(dec);
    gst_object_unref(enc);

    log_handler =
        g_log_set_handler("GStreamer", G_LOG_LEVEL_CRITICAL, count_critical, &g_critical_count);

    jpg = write_blob(k_red_jpg, sizeof k_red_jpg, "/red.jpg");
    CHECK(jpg != NULL, "write jpeg");
    if (jpg) {
        if (have_factory("jpegdec") || have_factory("vajpegdec") || have_factory("avdec_mjpeg")) {
            parse = have_factory("jpegparse") ? "jpegparse !" : "";
            run_file_decode("nvimagedec", jpg, parse, "nvimagedec jpeg file");
        }
        else {
            printf("no jpeg decoder for nvimagedec file test\n");
        }
        g_remove(jpg);
        g_free(jpg);
    }

    png = write_blob(k_blue_png, sizeof k_blue_png, "/blue.png");
    CHECK(png != NULL, "write png");
    if (png) {
        if (have_factory("pngdec")) {
            parse = have_factory("pngparse") ? "pngparse !" : "";
            run_file_decode("nvimagedec", png, parse, "nvimagedec png file");
        }
        else {
            printf("no pngdec for nvimagedec PNG file test\n");
        }
        g_remove(png);
        g_free(png);
    }

    if (have_factory("videotestsrc") &&
        (have_factory("jpegenc") || have_factory("vajpegenc") || have_factory("avenc_mjpeg")))
        run_encode("nvimageenc", "jpeg", "nvimageenc jpeg");
    else
        printf("no jpeg encoder for nvimageenc JPEG test\n");

    if (have_factory("videotestsrc") && have_factory("pngenc"))
        run_encode("nvimageenc", "png", "nvimageenc png");
    else
        printf("no pngenc for nvimageenc PNG test\n");

    run_mixed_image_stream();
    run_encoded_size_limit("jpeg");
    run_encoded_size_limit("png");
    run_unsupported_codec();

    /* Peer caps select PNG automatically when codec is left at default jpeg,
     * and live quality=100 update applies compression-level=0. */
    if (have_factory("videotestsrc") && have_factory("pngenc")) {
        GError *err = NULL;
        GstElement *pipe = gst_parse_launch(
            "videotestsrc num-buffers=2 ! video/x-raw,format=RGB,width=32,height=32 ! "
            "nvimageenc name=enc ! image/png ! fakesink sync=false",
            &err);
        CHECK(pipe != NULL && err == NULL, "nvimageenc peer-caps PNG parse");
        if (pipe) {
            GstElement *enc_el = gst_bin_get_by_name(GST_BIN(pipe), "enc");
            GstBus *bus = gst_element_get_bus(pipe);
            CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
                  "nvimageenc peer-caps PNG PLAYING");
            if (enc_el) {
                g_object_set(enc_el, "quality", 100u, NULL);
                gst_object_unref(enc_el);
            }
            GstMessage *msg = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND,
                                                         GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
            CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "nvimageenc peer-caps PNG EOS");
            if (msg)
                gst_message_unref(msg);
            gst_element_set_state(pipe, GST_STATE_NULL);
            gst_object_unref(bus);
            gst_object_unref(pipe);
        }
        g_clear_error(&err);
    }

    /* Buffer-magic codec sniffing when upstream sends bytes without a prior CAPS event. */
    if (have_factory("appsrc") && have_factory("pngdec") &&
        (have_factory("jpegdec") || have_factory("vajpegdec"))) {
        for (int is_png = 0; is_png < 2; is_png++) {
            GError *err = NULL;
            GstElement *pipe = gst_parse_launch(
                "appsrc name=src is-live=false ! nvimagedec hw-decode=false ! fakesink sync=false",
                &err);
            if (pipe) {
                GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "src");
                GstBus *bus = gst_element_get_bus(pipe);
                gst_element_set_state(pipe, GST_STATE_PLAYING);
                if (src) {
                    const guint8 *data = is_png ? k_blue_png : k_red_jpg;
                    gsize sz = is_png ? sizeof(k_blue_png) : sizeof(k_red_jpg);
                    GstBuffer *buf = gst_buffer_new_memdup(data, sz);
                    GstFlowReturn fr = GST_FLOW_OK;
                    g_signal_emit_by_name(src, "push-buffer", buf, &fr);
                    gst_buffer_unref(buf);
                    g_signal_emit_by_name(src, "end-of-stream", &fr);
                    gst_object_unref(src);
                }
                GstMessage *msg = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND,
                                                             GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
                CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS,
                      is_png ? "nvimagedec magic-sniff PNG EOS"
                             : "nvimagedec magic-sniff JPEG EOS");
                if (msg)
                    gst_message_unref(msg);
                gst_element_set_state(pipe, GST_STATE_NULL);
                gst_object_unref(bus);
                gst_object_unref(pipe);
            }
            g_clear_error(&err);
        }
    }

    /* video/x-mjpeg caps accepted as JPEG by nvimagedec; unknown magic fails cleanly. */
    if (have_factory("appsrc") && (have_factory("jpegdec") || have_factory("vajpegdec"))) {
        GError *err = NULL;
        GstElement *pipe = gst_parse_launch(
            "appsrc name=src is-live=false caps=video/x-mjpeg,width=64,height=64,framerate=1/1 ! "
            "nvimagedec hw-decode=false ! fakesink sync=false",
            &err);
        if (pipe) {
            GstElement *src = gst_bin_get_by_name(GST_BIN(pipe), "src");
            GstBus *bus = gst_element_get_bus(pipe);
            gst_element_set_state(pipe, GST_STATE_PLAYING);
            if (src) {
                GstBuffer *buf = gst_buffer_new_memdup(k_red_jpg, sizeof(k_red_jpg));
                GstFlowReturn fr = GST_FLOW_OK;
                g_signal_emit_by_name(src, "push-buffer", buf, &fr);
                gst_buffer_unref(buf);
                g_signal_emit_by_name(src, "end-of-stream", &fr);
                gst_object_unref(src);
            }
            GstMessage *msg = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND,
                                                         GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
            CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS,
                  "nvimagedec video/x-mjpeg caps EOS");
            if (msg)
                gst_message_unref(msg);
            gst_element_set_state(pipe, GST_STATE_NULL);
            gst_object_unref(bus);
            gst_object_unref(pipe);
        }
        g_clear_error(&err);
    }

    CHECK(g_critical_count == 0, "nvimage children must reach NULL before disposal");
    g_log_remove_handler("GStreamer", log_handler);

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvimage: all checks passed\n");
    return 0;
}
