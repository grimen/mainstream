/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * VA live decode for nvjpegdec (issue #199). SKIP without vajpegdec.
 * JPEG appsrc → nvjpegdec hw-decode=true → fakesink, ≥1 RGB buffer, inner
 * factory vajpegdec. No display.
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

int main(int argc, char **argv)
{
    GError *err = NULL;
    GstElement *pipe, *src, *dec, *sink, *inner;
    GstElementFactory *f;
    GstPad *pad;
    GstBus *bus;
    GstMessage *msg;
    GstBuffer *buf;
    GstFlowReturn fret = GST_FLOW_OK;
    const char *iname;
    guint nbuf = 0;

    gst_init(&argc, &argv);
    CHECK(gst_nv_image_register(NULL), "register");
    if (!have_factory("vajpegdec") || !have_factory("appsrc")) {
        printf("SKIP nvjpegdec VA: need vajpegdec and appsrc\n");
        return 0;
    }
    pipe = gst_parse_launch("appsrc name=src format=time is-live=false "
                            "caps=image/jpeg,width=64,height=64 ! "
                            "nvjpegdec name=dec hw-decode=true ! "
                            "fakesink name=sink sync=false",
                            &err);
    CHECK(pipe != NULL, "parse");
    if (!pipe) {
        if (err) {
            fprintf(stderr, "parse: %s\n", err->message);
            g_error_free(err);
        }
        return 1;
    }
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    dec = gst_bin_get_by_name(GST_BIN(pipe), "dec");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    pad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    if (pad)
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, count_buf, &nbuf, NULL);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "PLAYING");
    buf = gst_buffer_new_memdup(k_red_jpg, sizeof k_red_jpg);
    GST_BUFFER_PTS(buf) = 0;
    g_signal_emit_by_name(src, "push-buffer", buf, &fret);
    gst_buffer_unref(buf);
    CHECK(fret == GST_FLOW_OK, "push");
    g_signal_emit_by_name(src, "end-of-stream", &fret);
    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL va decode: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS");
        CHECK(nbuf >= 1, ">=1 buffer");
    }
    inner = dec ? gst_bin_get_by_name(GST_BIN(dec), "codec") : NULL;
    f = inner ? gst_element_get_factory(inner) : NULL;
    iname = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : "";
    CHECK(g_strcmp0(iname, "vajpegdec") == 0, "inner vajpegdec");
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (pad)
        gst_object_unref(pad);
    if (inner)
        gst_object_unref(inner);
    if (src)
        gst_object_unref(src);
    if (dec)
        gst_object_unref(dec);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvjpeg_va: vajpegdec path ok\n");
    return 0;
}
