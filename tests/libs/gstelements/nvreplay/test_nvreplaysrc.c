/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvreplaysrc (factory formerly named nvreplay).
 *
 * Derived BEFORE implementation from:
 *   - / PARITY §4: loop a file URI (filesrc / nvurisrcbin wrap).
 *     Properties `uri` and `file-loop`. Do not rewrite nvurisrcbin except
 *     factory_make. Out: includes/.
 *   - DS 9.1 `nvreplay` is the MOT-label replay transform
 *     (src/gst-plugins/gst-nvreplay, test_nvreplay.c). The loop source
 *     keeps working under the mainstream-only factory `nvreplaysrc`, same
 *     plugin, same rank.
 *   - Packet brief: GstBin source; inner is nvurisrcbin else filesrc.
 *
 * CPU CI: property / caps / rank only — no decoder, no PLAYING.
 * Live loop is test_nvreplaysrc_live.c (SKIP without decoder).
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>

#include "gstnvreplay.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static const char *k_ds_props[] = {"uri", "file-loop"};

static GstElement *make_src(void)
{
    GstElement *e = gst_element_factory_make("nvreplaysrc", NULL);
    CHECK(e != NULL, "nvreplaysrc factory");
    return e;
}

static gboolean caps_has(const GstCaps *caps, const char *needle)
{
    gchar *s;
    gboolean ok;

    if (!caps)
        return FALSE;
    s = gst_caps_to_string(caps);
    ok = s && strstr(s, needle) != NULL;
    g_free(s);
    return ok;
}

static gboolean have_factory(const char *name)
{
    GstElementFactory *f = gst_element_factory_find(name);
    if (!f)
        return FALSE;
    gst_object_unref(f);
    return TRUE;
}

static GstElement *direct_child_by_factory(GstElement *bin, const char *name)
{
    GstIterator *it;
    GValue v = G_VALUE_INIT;
    GstElement *found = NULL;

    if (!GST_IS_BIN(bin))
        return NULL;
    it = gst_bin_iterate_elements(GST_BIN(bin));
    while (gst_iterator_next(it, &v) == GST_ITERATOR_OK) {
        GstElement *e = g_value_get_object(&v);
        GstElementFactory *f = gst_element_get_factory(e);
        const gchar *fn = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : NULL;
        if (fn && strcmp(fn, name) == 0) {
            found = gst_object_ref(e);
            g_value_unset(&v);
            break;
        }
        g_value_unset(&v);
    }
    gst_iterator_free(it);
    return found;
}

static void test_factory_gtype_rank(void)
{
    GstElement *e = make_src();
    GstElementFactory *f;
    GstElementClass *klass;
    const gchar *klass_str;
    guint rank;

    if (!e)
        return;
    CHECK(GST_IS_BIN(e), "nvreplaysrc is a GstBin");
    CHECK(GST_OBJECT_FLAG_IS_SET(e, GST_ELEMENT_FLAG_SOURCE), "GST_ELEMENT_FLAG_SOURCE");
    CHECK(!GST_IS_BASE_TRANSFORM(e), "nvreplaysrc is a source, not GstBaseTransform");
    f = gst_element_get_factory(e);
    CHECK(f != NULL, "factory from instance");
    if (f) {
        const gchar *name = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f));
        CHECK(name && strcmp(name, "nvreplaysrc") == 0, "factory name nvreplaysrc");
        rank = gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f));
        CHECK(rank == GST_RANK_PRIMARY, "rank PRIMARY");
    }
    klass = GST_ELEMENT_GET_CLASS(e);
    klass_str = gst_element_class_get_metadata(klass, GST_ELEMENT_METADATA_KLASS);
    CHECK(klass_str && strstr(klass_str, "Source") != NULL, "klass Source");
    CHECK(gst_element_class_get_pad_template(klass, "sink") == NULL,
          "no sink pad (source factory, not MOT-label transform)");
    gst_object_unref(e);
}

static void test_ds_property_names(void)
{
    GstElement *e = make_src();
    GObjectClass *klass;
    size_t i;

    if (!e)
        return;
    klass = G_OBJECT_GET_CLASS(e);
    for (i = 0; i < G_N_ELEMENTS(k_ds_props); i++) {
        GParamSpec *ps = g_object_class_find_property(klass, k_ds_props[i]);
        CHECK(ps != NULL, k_ds_props[i]);
    }
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_src();
    gchar *uri = (gchar *)"x";
    gboolean loop = TRUE;

    if (!e)
        return;
    g_object_get(e, "uri", &uri, "file-loop", &loop, NULL);
    CHECK(uri == NULL, "uri default NULL");
    CHECK(loop == FALSE, "file-loop default FALSE (same as nvurisrcbin)");
    gst_object_unref(e);
}

static void test_property_roundtrip(void)
{
    GstElement *e = make_src();
    gchar *uri = NULL;
    gboolean loop = FALSE;

    if (!e)
        return;
    g_object_set(e, "uri", "file:///tmp/a.mp4", "file-loop", TRUE, NULL);
    g_object_get(e, "uri", &uri, "file-loop", &loop, NULL);
    CHECK(uri && strcmp(uri, "file:///tmp/a.mp4") == 0, "uri file:// roundtrip");
    CHECK(loop == TRUE, "file-loop set TRUE");
    g_free(uri);
    g_object_set(e, "uri", "file:///tmp/b.h264", "file-loop", FALSE, NULL);
    g_object_get(e, "uri", &uri, "file-loop", &loop, NULL);
    CHECK(uri && strcmp(uri, "file:///tmp/b.h264") == 0, "uri second file:// roundtrip");
    CHECK(loop == FALSE, "file-loop set FALSE");
    g_free(uri);
    gst_object_unref(e);
}

static void test_pad_template(void)
{
    GstElement *e = make_src();
    GstElementClass *klass;
    GstPadTemplate *src;
    GstPad *pad;
    GstCaps *caps;

    if (!e)
        return;
    klass = GST_ELEMENT_GET_CLASS(e);
    src = gst_element_class_get_pad_template(klass, "src");
    CHECK(src != NULL, "pad template src");
    if (src) {
        CHECK(GST_PAD_TEMPLATE_DIRECTION(src) == GST_PAD_SRC, "src is SRC");
        CHECK(GST_PAD_TEMPLATE_PRESENCE(src) == GST_PAD_ALWAYS, "src ALWAYS");
        caps = gst_pad_template_get_caps(src);
        CHECK(caps_has(caps, "video/x-raw") || caps_has(caps, "ANY") || caps_has(caps, "NV12"),
              "src caps video");
        if (caps)
            gst_caps_unref(caps);
    }
    pad = gst_element_get_static_pad(e, "src");
    CHECK(pad != NULL, "static src pad present");
    if (pad)
        gst_object_unref(pad);
    gst_object_unref(e);
}

static void test_inner_factory(void)
{
    GstElement *e = make_src();
    GstElement *nvuri, *filesrc, *uridecode;

    if (!e)
        return;
    nvuri = direct_child_by_factory(e, "nvurisrcbin");
    filesrc = direct_child_by_factory(e, "filesrc");
    uridecode = direct_child_by_factory(e, "uridecodebin");
    CHECK(nvuri != NULL || filesrc != NULL, "direct inner is nvurisrcbin or filesrc");
    CHECK(uridecode == NULL, "do not factory_make uridecodebin as nvreplaysrc inner");
    if (nvuri && have_factory("nvurisrcbin")) {
        gchar *uri = NULL;
        gboolean loop = TRUE;
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(nvuri), "uri"))
            g_object_get(nvuri, "uri", &uri, NULL);
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(nvuri), "file-loop"))
            g_object_get(nvuri, "file-loop", &loop, NULL);
        CHECK(uri == NULL, "inner nvurisrcbin uri follows default");
        CHECK(loop == FALSE, "inner nvurisrcbin file-loop follows default");
        g_free(uri);
    }
    if (nvuri)
        gst_object_unref(nvuri);
    if (filesrc)
        gst_object_unref(filesrc);
    if (uridecode)
        gst_object_unref(uridecode);
    gst_object_unref(e);
}

static void test_forwards_uri_file_loop(void)
{
    GstElement *e = make_src();
    GstElement *inner;

    if (!e)
        return;
    g_object_set(e, "uri", "file:///tmp/replay.mp4", "file-loop", TRUE, NULL);
    inner = direct_child_by_factory(e, "nvurisrcbin");
    if (!inner)
        inner = direct_child_by_factory(e, "filesrc");
    CHECK(inner != NULL, "inner after set_property");
    if (inner) {
        GstElementFactory *f = gst_element_get_factory(inner);
        const gchar *fn = f ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(f)) : NULL;
        if (fn && strcmp(fn, "nvurisrcbin") == 0) {
            gchar *uri = NULL;
            gboolean loop = FALSE;
            g_object_get(inner, "uri", &uri, "file-loop", &loop, NULL);
            CHECK(uri && strcmp(uri, "file:///tmp/replay.mp4") == 0, "forward uri to nvurisrcbin");
            CHECK(loop == TRUE, "forward file-loop to nvurisrcbin");
            g_free(uri);
        }
        else if (fn && strcmp(fn, "filesrc") == 0) {
            gchar *loc = NULL;
            if (g_object_class_find_property(G_OBJECT_GET_CLASS(inner), "location")) {
                g_object_get(inner, "location", &loc, NULL);
                CHECK(loc && strcmp(loc, "/tmp/replay.mp4") == 0,
                      "filesrc location from file:// URI");
                g_free(loc);
            }
        }
        gst_object_unref(inner);
    }
    gst_object_unref(e);
}

static void test_missing_uri_fails_paused(void)
{
    GstElement *e = make_src();
    GstStateChangeReturn ret;

    if (!e)
        return;
    ret = gst_element_set_state(e, GST_STATE_PAUSED);
    CHECK(ret == GST_STATE_CHANGE_FAILURE, "PAUSED without uri fails");
    gst_element_set_state(e, GST_STATE_NULL);
    g_object_set(e, "uri", "", NULL);
    ret = gst_element_set_state(e, GST_STATE_PAUSED);
    CHECK(ret == GST_STATE_CHANGE_FAILURE, "PAUSED with empty uri fails");
    gst_element_set_state(e, GST_STATE_NULL);
    gst_object_unref(e);
}

static void test_uri_variants(void)
{
    GstElement *e = make_src();
    GstElement *filesrc;

    if (!e)
        return;
    filesrc = direct_child_by_factory(e, "filesrc");
    if (filesrc) {
        gchar *loc = NULL;
        g_object_set(e, "uri", "/tmp/plain.mp4", NULL);
        g_object_get(filesrc, "location", &loc, NULL);
        CHECK(loc && strcmp(loc, "/tmp/plain.mp4") == 0, "plain path forwarded to filesrc");
        g_free(loc);
        loc = NULL;

        g_object_set(e, "uri", "file:not-valid", NULL);
        g_object_get(filesrc, "location", &loc, NULL);
        CHECK(loc == NULL, "malformed file: URI yields NULL location");
        g_free(loc);
        gst_object_unref(filesrc);
    }
    gst_object_unref(e);
}

typedef struct {
    GMainLoop *loop;
    guint buffers;
    guint want;
    gboolean looping;
    gboolean got_eos;
    gboolean got_error;
} LoopRun;

static gboolean on_loop_timeout(gpointer user)
{
    g_main_loop_quit(user);
    return G_SOURCE_REMOVE;
}

static gboolean on_loop_bus(GstBus *bus, GstMessage *msg, gpointer user)
{
    LoopRun *r = user;
    (void)bus;
    if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS) {
        r->got_eos = TRUE;
        if (!r->looping)
            g_main_loop_quit(r->loop);
    }
    else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *err = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &err, &dbg);
        fprintf(stderr, "nvreplaysrc loop error: %s (%s)\n", err ? err->message : "?",
                dbg ? dbg : "");
        g_clear_error(&err);
        g_free(dbg);
        r->got_error = TRUE;
        g_main_loop_quit(r->loop);
    }
    return TRUE;
}

static GstPadProbeReturn on_loop_sink_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    LoopRun *r = user;
    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER) {
        r->buffers++;
        if (r->looping && r->want && r->buffers >= r->want)
            g_main_loop_quit(r->loop);
    }
    return GST_PAD_PROBE_OK;
}

static gboolean run_oneshot_pipeline(const char *desc)
{
    GError *err = NULL;
    GstElement *pipe = gst_parse_launch(desc, &err);
    GstBus *bus;
    GstMessage *msg;
    gboolean ok = FALSE;

    if (!pipe) {
        g_clear_error(&err);
        return FALSE;
    }
    bus = gst_element_get_bus(pipe);
    if (gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE) {
        msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        ok = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
        if (msg)
            gst_message_unref(msg);
    }
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    return ok;
}

static gboolean run_loop_playback(const char *uri, gboolean file_loop, guint want, LoopRun *out)
{
    GError *err = NULL;
    gchar *desc = g_strdup_printf("nvreplaysrc name=src uri=%s file-loop=%s ! "
                                  "fakesink name=sink sync=false",
                                  uri, file_loop ? "true" : "false");
    GstElement *pipe = gst_parse_launch(desc, &err);
    GstElement *sink;
    GstPad *sinkpad;
    GstBus *bus;
    guint tid;

    g_free(desc);
    memset(out, 0, sizeof(*out));
    if (!pipe) {
        g_clear_error(&err);
        return FALSE;
    }
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    if (sinkpad)
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, on_loop_sink_probe, out, NULL);

    out->looping = file_loop;
    out->want = want;
    out->loop = g_main_loop_new(NULL, FALSE);
    bus = gst_element_get_bus(pipe);
    gst_bus_add_watch(bus, on_loop_bus, out);
    tid = g_timeout_add(15 * 1000, on_loop_timeout, out->loop);

    if (gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE)
        g_main_loop_run(out->loop);
    else
        out->got_error = TRUE;

    g_source_remove(tid);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_bus_remove_watch(bus);
    gst_object_unref(bus);
    if (sinkpad)
        gst_object_unref(sinkpad);
    if (sink)
        gst_object_unref(sink);
    gst_object_unref(pipe);
    g_main_loop_unref(out->loop);
    out->loop = NULL;
    return !out->got_error;
}

static void test_filesrc_fallback_loop(void)
{
    gchar *tmpdir = NULL;
    gchar *av_clip = NULL;
    gchar *av_uri = NULL;
    gchar *raw_clip = NULL;
    gchar *raw_uri = NULL;
    LoopRun r;

    if (have_factory("nvurisrcbin") || !have_factory("filesrc") || !have_factory("decodebin") ||
        !have_factory("videotestsrc") || !have_factory("jpegenc") || !have_factory("jpegdec") ||
        !have_factory("matroskamux")) {
        return;
    }

    tmpdir = g_dir_make_tmp("nvreplaysrc-unit-XXXXXX", NULL);
    if (!tmpdir)
        return;
    av_clip = g_build_filename(tmpdir, "av.mkv", NULL);
    if (have_factory("audiotestsrc")) {
        gchar *gen =
            g_strdup_printf("matroskamux name=m ! filesink location=%s "
                            "videotestsrc num-buffers=4 ! "
                            "video/x-raw,format=I420,width=32,height=32,framerate=30/1 "
                            "! jpegenc ! m. "
                            "audiotestsrc num-buffers=4 ! audio/x-raw,rate=8000,channels=1 ! m.",
                            av_clip);
        CHECK(run_oneshot_pipeline(gen), "generate audio+video mkv clip");
        g_free(gen);
    }
    else {
        gchar *gen = g_strdup_printf("videotestsrc num-buffers=4 ! "
                                     "video/x-raw,format=I420,width=32,height=32,framerate=30/1 "
                                     "! jpegenc ! matroskamux ! filesink location=%s",
                                     av_clip);
        CHECK(run_oneshot_pipeline(gen), "generate video mkv clip");
        g_free(gen);
    }

    av_uri = gst_filename_to_uri(av_clip, NULL);
    if (av_uri) {
        CHECK(run_loop_playback(av_uri, FALSE, 0, &r), "filesrc oneshot ran");
        CHECK(r.got_eos && r.buffers == 4, "filesrc oneshot delivers 4 video frames and EOS");

        CHECK(run_loop_playback(av_uri, TRUE, 8, &r), "filesrc seek loop ran");
        CHECK(r.buffers >= 8, "filesrc seek loop repeats clip (>=8 frames)");
    }

    /* Raw Annex-B H.264 stream has no container index: TIME seek fails and BYTES seek
     * or READY-cycle restart_inner loops the stream cleanly. */
    if (have_factory("x264enc") && have_factory("h264parse") &&
        (have_factory("avdec_h264") || have_factory("openh264dec"))) {
        raw_clip = g_build_filename(tmpdir, "raw.h264", NULL);
        gchar *gen = g_strdup_printf(
            "videotestsrc num-buffers=4 ! "
            "video/x-raw,format=I420,width=64,height=64,framerate=30/1 "
            "! x264enc tune=zerolatency speed-preset=ultrafast byte-stream=true bframes=0 "
            "key-int-max=4 ! video/x-h264,stream-format=byte-stream,alignment=au "
            "! filesink location=%s",
            raw_clip);
        if (run_oneshot_pipeline(gen)) {
            raw_uri = gst_filename_to_uri(raw_clip, NULL);
            if (raw_uri) {
                CHECK(run_loop_playback(raw_uri, TRUE, 6, &r), "raw h264 filesrc loop ran");
                CHECK(r.buffers >= 6, "raw h264 filesrc loop repeats (>=6 frames)");
            }
        }
        g_free(gen);
        unlink(raw_clip);
    }

    g_free(raw_uri);
    g_free(raw_clip);
    g_free(av_uri);
    unlink(av_clip);
    rmdir(tmpdir);
    g_free(av_clip);
    g_free(tmpdir);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nv_replay_register(NULL), "register nvreplay plugin features");
    test_factory_gtype_rank();
    test_ds_property_names();
    test_property_defaults();
    test_property_roundtrip();
    test_pad_template();
    test_inner_factory();
    test_forwards_uri_file_loop();
    test_missing_uri_fails_paused();
    test_uri_variants();
    test_filesrc_fallback_loop();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvreplaysrc contract ok\n");
    return 0;
}
