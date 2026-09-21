/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live gate for nvstreammux audio pads (issue #268), written from the
 * packet contract BEFORE implementation:
 *
 *   SKIP without audiotestsrc.
 *   Else: videotestsrc + audiotestsrc → nvstreammux PLAYING until ≥1
 *   audio buffer on src_audio (and video still appears on src).
 *
 * CPU CI without gst-plugins-base must SKIP (^SKIP), not FAIL.
 * Pad/NvBufAudio unit tests stay in test_nvstreammux_audio.c.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>

#include "gstnvstreammux.h"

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

static GstPadProbeReturn on_buf(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    guint *n = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        (*n)++;
    return GST_PAD_PROBE_OK;
}

int main(int argc, char **argv)
{
    GstElement *pipe, *vsink, *asink;
    GstPad *vpad, *apad;
    GstBus *bus;
    GstMessage *msg;
    GError *err = NULL;
    guint n_video = 0, n_audio = 0;
    const char *desc;

    gst_init(&argc, &argv);
    if (!gst_nvmultistream_register(NULL)) {
        fprintf(stderr, "FAIL register nvstreammux\n");
        return 1;
    }
    if (!have_factory("audiotestsrc")) {
        printf("SKIP no audiotestsrc\n");
        return 0;
    }

    desc = "videotestsrc num-buffers=8 is-live=false ! "
           "video/x-raw,format=NV12,width=16,height=16,framerate=30/1 ! mux.sink_0 "
           "audiotestsrc num-buffers=8 is-live=false ! "
           "audio/x-raw,format=S16LE,rate=48000,channels=1,layout=interleaved ! mux.sink_audio_0 "
           "nvstreammux name=mux batch-size=1 width=16 height=16 batched-push-timeout=40000 "
           "mux.src ! fakesink name=vsink sync=false async=false "
           "mux.src_audio ! fakesink name=asink sync=false async=false";
    pipe = gst_parse_launch(desc, &err);
    if (!pipe) {
        fprintf(stderr, "FAIL parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 1;
    }
    vsink = gst_bin_get_by_name(GST_BIN(pipe), "vsink");
    asink = gst_bin_get_by_name(GST_BIN(pipe), "asink");
    CHECK(vsink && asink, "named fakesinks");
    vpad = vsink ? gst_element_get_static_pad(vsink, "sink") : NULL;
    apad = asink ? gst_element_get_static_pad(asink, "sink") : NULL;
    if (vpad)
        gst_pad_add_probe(vpad, GST_PAD_PROBE_TYPE_BUFFER, on_buf, &n_video, NULL);
    if (apad)
        gst_pad_add_probe(apad, GST_PAD_PROBE_TYPE_BUFFER, on_buf, &n_audio, NULL);

    if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        fprintf(stderr, "FAIL PLAYING\n");
        if (vpad)
            gst_object_unref(vpad);
        if (apad)
            gst_object_unref(apad);
        if (vsink)
            gst_object_unref(vsink);
        if (asink)
            gst_object_unref(asink);
        gst_object_unref(pipe);
        return 1;
    }

    bus = gst_element_get_bus(pipe);
    msg = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL bus: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    CHECK(n_audio >= 1, "≥1 audio buffer out");
    CHECK(n_video >= 1, "video still emitted");

    if (msg)
        gst_message_unref(msg);
    gst_object_unref(bus);
    gst_element_set_state(pipe, GST_STATE_NULL);
    if (vpad)
        gst_object_unref(vpad);
    if (apad)
        gst_object_unref(apad);
    if (vsink)
        gst_object_unref(vsink);
    if (asink)
        gst_object_unref(asink);
    gst_object_unref(pipe);

    if (g_fail) {
        fprintf(stderr, "%d checks failed (video=%u audio=%u)\n", g_fail, n_video, n_audio);
        return 1;
    }
    printf("nvstreammux_audio_live: PLAYING video=%u audio=%u\n", n_video, n_audio);
    return 0;
}
