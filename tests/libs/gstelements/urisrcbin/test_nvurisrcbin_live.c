/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live file:// decode for nvurisrcbin, written from the packet
 * contract BEFORE implementation:
 *
 *   SKIP without uridecodebin, nvv4l2decoder, or a generated H.264 clip.
 *   Else: nvurisrcbin uri=file://... ! fakesink PLAYING → EOS, ≥1 video
 *   buffer on vsrc_0, inner factory nvv4l2decoder (not only avdec_h264).
 *   RTSP: SKIP without a local RTSP server (do not fail the suite).
 *
 * CPU CI has no VA / no media file — this binary must SKIP (^SKIP), not FAIL.
 * Property/caps tests stay in test_nvurisrcbin.c.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>

#define FRAME_W 256
#define FRAME_H 256
#define NUM_BUFFERS 12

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

static GstPadProbeReturn count_buffers(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    guint *n = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        (*n)++;
    return GST_PAD_PROBE_OK;
}

static gboolean run_pipeline_eos(const char *desc, const char *what)
{
    GError *err = NULL;
    GstElement *pipe;
    GstBus *bus;
    GstMessage *msg;
    gboolean ok = FALSE;

    pipe = gst_parse_launch(desc, &err);
    if (!pipe) {
        fprintf(stderr, "%s parse: %s\n", what, err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    bus = gst_element_get_bus(pipe);
    if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        fprintf(stderr, "%s PLAYING failed\n", what);
        gst_object_unref(bus);
        gst_object_unref(pipe);
        return FALSE;
    }
    msg = gst_bus_timed_pop_filtered(bus, 25 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS)
        ok = TRUE;
    else if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "%s: %s (%s)\n", what, e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
    }
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    return ok;
}

static gboolean generate_clip(const char *path)
{
    const char *enc = NULL;
    const char *parse = have_factory("h264parse") ? "h264parse ! " : "";
    const char *mux = NULL;
    const char *fmt = "I420";
    gchar *desc;
    gboolean ok;

    if (!have_factory("videotestsrc"))
        return FALSE;
    if (have_factory("x264enc"))
        enc = "x264enc tune=zerolatency speed-preset=ultrafast bframes=0 key-int-max=15";
    else if (have_factory("vah264enc")) {
        enc = "vah264enc";
        fmt = "NV12";
    }
    else if (have_factory("nvv4l2h264enc")) {
        enc = "nvv4l2h264enc";
        fmt = "NV12";
    }
    else
        return FALSE;

    if (have_factory("qtmux"))
        mux = "qtmux";
    else if (have_factory("mp4mux"))
        mux = "mp4mux";

    if (mux) {
        desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                               "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1 ! "
                               "%s ! %s%s ! filesink location=%s",
                               NUM_BUFFERS, fmt, FRAME_W, FRAME_H, enc, parse, mux, path);
    }
    else {
        desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                               "video/x-raw,format=%s,width=%d,height=%d,framerate=30/1 ! "
                               "%s ! video/x-h264,stream-format=byte-stream,alignment=au ! "
                               "%sfilesink location=%s",
                               NUM_BUFFERS, fmt, FRAME_W, FRAME_H, enc, parse, path);
    }
    ok = run_pipeline_eos(desc, "clip generate");
    g_free(desc);
    return ok && access(path, R_OK) == 0;
}

static gboolean walk_bin_factories(GstBin *bin, const char *want, gboolean print)
{
    GstIterator *it;
    gboolean found = FALSE;

    it = gst_bin_iterate_recurse(bin);
    for (;;) {
        GValue v = G_VALUE_INIT;
        GstIteratorResult r = gst_iterator_next(it, &v);
        if (r == GST_ITERATOR_OK) {
            GstElement *e = g_value_get_object(&v);
            GstElementFactory *f = gst_element_get_factory(e);
            const gchar *n = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : NULL;
            if (n && strcmp(n, want) == 0)
                found = TRUE;
            if (print && n &&
                (g_str_has_prefix(n, "avdec_") || g_str_has_prefix(n, "vah264") ||
                 g_str_has_prefix(n, "nvv4l2")))
                printf("child factory: %s name=%s\n", n, GST_OBJECT_NAME(e));
            g_value_unset(&v);
        }
        else if (r == GST_ITERATOR_RESYNC) {
            gst_iterator_resync(it);
        }
        else {
            break;
        }
    }
    gst_iterator_free(it);
    return found;
}

static gboolean factory_in_bin(GstBin *bin, const char *want)
{
    return walk_bin_factories(bin, want, TRUE);
}

static gboolean has_avdec_h264(GstBin *bin)
{
    return walk_bin_factories(bin, "avdec_h264", FALSE);
}

static void test_file_uri_eos(const char *uri)
{
    GError *err = NULL;
    GstElement *pipe, *src, *sink;
    GstPad *sinkpad, *vsrc;
    GstBus *bus;
    GstMessage *msg;
    guint buffers = 0;
    gchar *desc;

    desc = g_strdup_printf("nvurisrcbin name=src uri=%s disable-audio=true ! "
                           "fakesink name=sink sync=false",
                           uri);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    CHECK(pipe != NULL, "parse nvurisrcbin ! fakesink");
    if (!pipe) {
        if (err) {
            fprintf(stderr, "parse: %s\n", err->message);
            g_error_free(err);
        }
        return;
    }

    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    CHECK(src != NULL, "nvurisrcbin in pipeline");
    CHECK(sink != NULL, "fakesink in pipeline");
    sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    CHECK(sinkpad != NULL, "fakesink sink pad");
    if (sinkpad)
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, &buffers, NULL);

    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "file:// PLAYING");
    msg = gst_bus_timed_pop_filtered(bus, 25 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    CHECK(msg != NULL, "file:// bus message");
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        fprintf(stderr, "FAIL file:// decode: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        g_fail++;
    }
    else {
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "file:// EOS");
    }
    if (msg)
        gst_message_unref(msg);

    vsrc = src ? gst_element_get_static_pad(src, "vsrc_0") : NULL;
    CHECK(vsrc != NULL, "sometimes pad vsrc_0 after PLAYING");
    if (vsrc) {
        GstCaps *cur = gst_pad_get_current_caps(vsrc);
        if (cur) {
            gchar *s = gst_caps_to_string(cur);
            printf("vsrc_0 caps: %s\n", s ? s : "?");
            g_free(s);
            gst_caps_unref(cur);
        }
        gst_object_unref(vsrc);
    }

    CHECK(buffers >= 1, "≥1 video buffer");
    if (src) {
        gboolean inner = factory_in_bin(GST_BIN(src), "nvv4l2decoder");
        gboolean av = has_avdec_h264(GST_BIN(src));
        printf("inner nvv4l2decoder=%d avdec_h264=%d buffers=%u\n", inner, av, buffers);
        CHECK(inner, "inner decoder is nvv4l2decoder (not only avdec_h264)");
        if (inner && av)
            printf("note: avdec_h264 also present; nvv4l2decoder was selected\n");
    }

    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (sinkpad)
        gst_object_unref(sinkpad);
    if (sink)
        gst_object_unref(sink);
    if (src)
        gst_object_unref(src);
    gst_object_unref(pipe);
}

static void link_audio_pad(GstElement *src, GstPad *pad, gpointer user)
{
    GstElement *sink = (GstElement *)user;
    GstPad *sinkpad = gst_element_get_static_pad(sink, "sink");
    (void)src;
    if (sinkpad && !gst_pad_is_linked(sinkpad))
        (void)gst_pad_link(pad, sinkpad);
    if (sinkpad)
        gst_object_unref(sinkpad);
}

static void test_audio_uri_eos(const gchar *tmpdir)
{
    if (!have_factory("audiotestsrc") || !have_factory("wavenc") || !have_factory("audioconvert") ||
        !have_factory("audioresample"))
        return;
    gchar *wav = g_build_filename(tmpdir, "tone.wav", NULL);
    gchar *gen_desc = g_strdup_printf(
        "audiotestsrc num-buffers=5 ! audio/x-raw,format=S16LE,rate=16000,channels=1 ! "
        "wavenc ! filesink location=%s",
        wav);
    GError *err = NULL;
    GstElement *gen = gst_parse_launch(gen_desc, &err);
    g_free(gen_desc);
    g_clear_error(&err);
    if (!gen) {
        g_free(wav);
        return;
    }
    gst_element_set_state(gen, GST_STATE_PLAYING);
    GstBus *gbus = gst_element_get_bus(gen);
    GstMessage *gmsg =
        gst_bus_timed_pop_filtered(gbus, 10 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    gboolean gen_ok = gmsg && GST_MESSAGE_TYPE(gmsg) == GST_MESSAGE_EOS;
    if (gmsg)
        gst_message_unref(gmsg);
    gst_object_unref(gbus);
    gst_element_set_state(gen, GST_STATE_NULL);
    gst_object_unref(gen);
    if (!gen_ok) {
        unlink(wav);
        g_free(wav);
        return;
    }

    gchar *uri = gst_filename_to_uri(wav, NULL);
    GstElement *pipe = gst_pipeline_new("nvurisrcbin-audio-live");
    GstElement *src = gst_element_factory_make("nvurisrcbin", "src");
    GstElement *sink = gst_element_factory_make("fakesink", "sink");
    CHECK(uri && pipe && src && sink, "audio live pipeline elements");
    if (uri && pipe && src && sink) {
        g_object_set(src, "uri", uri, "disable-audio", FALSE, NULL);
        g_object_set(sink, "sync", FALSE, NULL);
        gst_bin_add_many(GST_BIN(pipe), src, sink, NULL);
        g_signal_connect(src, "pad-added", G_CALLBACK(link_audio_pad), sink);
        guint buffers = 0;
        GstPad *sinkpad = gst_element_get_static_pad(sink, "sink");
        if (sinkpad) {
            gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, &buffers, NULL);
            gst_object_unref(sinkpad);
        }
        gst_element_set_state(pipe, GST_STATE_PLAYING);
        GstBus *bus = gst_element_get_bus(pipe);
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "audio file:// EOS");
        if (msg)
            gst_message_unref(msg);
        gst_object_unref(bus);
        GstPad *asrc = gst_element_get_static_pad(src, "asrc_0");
        CHECK(asrc != NULL, "sometimes pad asrc_0 populated when disable-audio=false");
        if (asrc)
            gst_object_unref(asrc);
        CHECK(buffers >= 1, "audio stream produced >=1 buffer");
        gst_element_set_state(pipe, GST_STATE_NULL);
    }
    if (pipe)
        gst_object_unref(pipe);
    g_free(uri);
    unlink(wav);
    g_free(wav);
}

static void test_rtsp_without_server(void)
{
    const char *env = g_getenv("NVURISRC_RTSP_URI");

    if (env && env[0]) {
        printf("NVURISRC_RTSP_URI set; not exercised in v1 (no local server harness)\n");
        return;
    }
    printf("rtsp: no local server (not failing)\n");
}

int main(int argc, char **argv)
{
    gchar *tmpdir = NULL;
    gchar *clip = NULL;
    gchar *uri = NULL;
    GError *err = NULL;
    int rc = 0;

    gst_init(&argc, &argv);

    if (!have_factory("nvurisrcbin")) {
        printf("SKIP nvurisrcbin factory missing (GST_PLUGIN_PATH?)\n");
        return 0;
    }
    if (!have_factory("uridecodebin")) {
        printf("SKIP no uridecodebin\n");
        return 0;
    }
    if (!have_factory("nvv4l2decoder")) {
        printf("SKIP no nvv4l2decoder\n");
        return 0;
    }

    tmpdir = g_dir_make_tmp("nvurisrcbinXXXXXX", &err);
    if (!tmpdir) {
        printf("SKIP cannot create temp dir: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 0;
    }
    clip = g_build_filename(
        tmpdir, have_factory("qtmux") || have_factory("mp4mux") ? "clip.mp4" : "clip.h264", NULL);
    if (!generate_clip(clip)) {
        printf("SKIP cannot produce a clip (no x264enc/vah264enc/nvv4l2h264enc or mux)\n");
        g_free(clip);
        rmdir(tmpdir);
        g_free(tmpdir);
        return 0;
    }
    uri = gst_filename_to_uri(clip, NULL);
    if (!uri) {
        printf("SKIP cannot build file:// URI\n");
        unlink(clip);
        g_free(clip);
        rmdir(tmpdir);
        g_free(tmpdir);
        return 0;
    }
    printf("clip uri=%s\n", uri);
    test_file_uri_eos(uri);
    test_audio_uri_eos(tmpdir);

    /* RTSP is a separate skip — printed after file:// so CTest sees live result
     * unless the whole binary starts with SKIP. Do not fail without a server. */
    test_rtsp_without_server();

    unlink(clip);
    rmdir(tmpdir);
    g_free(clip);
    g_free(tmpdir);
    g_free(uri);

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        rc = 1;
    }
    return rc;
}
