/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvimagedec / nvimageenc (issue #199).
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
    0x01, 0x00, 0x4f, 0x25, 0xc4, 0xd6, 0x00, 0x00, 0x00, 0x61, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c,
    0xed, 0xcf, 0xc1, 0x09, 0x00, 0x20, 0x10, 0xc0, 0xb0, 0x13, 0xdc, 0x7f, 0x64, 0x71, 0x08, 0x1f,
    0x41, 0x68, 0x26, 0x68, 0xd7, 0xcc, 0x99, 0x9f, 0x6d, 0x1d, 0xf0, 0xaa, 0x01, 0xad, 0x01, 0xad,
    0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad,
    0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad,
    0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad, 0x01, 0xad,
    0x01, 0xad, 0x01, 0xad, 0x01, 0xed, 0x02, 0x00, 0xbe, 0x01, 0xfc, 0x41, 0xf5, 0xf3, 0x46, 0x00,
    0x00, 0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82};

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
    guint nbuf = 0;

    desc = g_strdup_printf("filesrc location=%s ! %s %s name=dec ! fakesink name=sink sync=false",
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
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_buf, &nbuf, NULL);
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
        CHECK(nbuf >= 1, tag);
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
    guint nbuf = 0;

    desc = g_strdup_printf("videotestsrc num-buffers=2 ! "
                           "video/x-raw,format=RGB,width=64,height=64,framerate=10/1 ! "
                           "%s codec=%s ! fakesink name=sink sync=false",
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
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_buf, &nbuf, NULL);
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
        CHECK(nbuf >= 1, tag);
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

int main(int argc, char **argv)
{
    GstElement *dec, *enc;
    guint gpu = 9, quality = 0, esz = 0;
    gboolean pool = FALSE;
    gchar *codec = NULL;
    gchar *jpg, *png;
    const char *parse;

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
    gst_object_unref(dec);
    gst_object_unref(enc);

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

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvimage: all checks passed\n");
    return 0;
}
