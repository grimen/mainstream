/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvurisrcbin file-loop + decoded-format coverage (issue #338), written from
 * the contract BEFORE implementation:
 *
 *   - DS 9.1 "file-loop": "Loop file sources after EOS". A looping file://
 *     source never posts EOS; frames keep coming and PTS stays monotonic
 *     across the wrap (DS rebases each pass by the accumulated segment).
 *   - file-loop=false: one pass, then EOS, exactly the clip's frame count.
 *   - type=uri: "Supports any URI supported by GStreamer". Whatever a software
 *     decoder emits (I420 / Y42B / Y444 here) must reach vsrc_0 in one of the
 *     vsrc_%u template formats, not fail with not-negotiated.
 *
 * Clips are Theora/Ogg from gst-plugins-base (theoraenc, oggmux), so no H.264
 * encoder is needed. SKIP (^SKIP) when those plugins are absent.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#define NUM_FRAMES 30
#define LOOP_TARGET (3 * NUM_FRAMES)

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    guint buffers;
    GstClockTime last_pts;
    gboolean pts_backwards;
} Counter;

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
    Counter *c = user;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    GstClockTime pts = buf ? GST_BUFFER_PTS(buf) : GST_CLOCK_TIME_NONE;

    (void)pad;
    if (GST_CLOCK_TIME_IS_VALID(pts)) {
        if (GST_CLOCK_TIME_IS_VALID(c->last_pts) && pts < c->last_pts)
            c->pts_backwards = TRUE;
        c->last_pts = pts;
    }
    g_atomic_int_inc(&c->buffers);
    return GST_PAD_PROBE_OK;
}

static gboolean make_clip(const char *path, const char *format)
{
    GError *err = NULL;
    GstElement *pipe;
    GstBus *bus;
    GstMessage *msg;
    gchar *desc;
    gboolean ok;

    desc = g_strdup_printf("videotestsrc num-buffers=%d ! "
                           "video/x-raw,format=%s,width=160,height=120,framerate=30/1 ! "
                           "theoraenc ! oggmux ! filesink location=%s",
                           NUM_FRAMES, format, path);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    if (!pipe) {
        g_clear_error(&err);
        return FALSE;
    }
    bus = gst_element_get_bus(pipe);
    gst_element_set_state(pipe, GST_STATE_PLAYING);
    msg = gst_bus_timed_pop_filtered(bus, 20 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    ok = msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS;
    if (msg)
        gst_message_unref(msg);
    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipe);
    return ok && access(path, R_OK) == 0;
}

typedef struct {
    GstElement *pipe;
    GstElement *src;
    GstPad *sinkpad;
    GstBus *bus;
    Counter count;
} Run;

static gboolean run_start(Run *r, const char *uri, gboolean loop)
{
    GError *err = NULL;
    GstElement *sink;
    gchar *desc;

    memset(r, 0, sizeof(*r));
    r->count.last_pts = GST_CLOCK_TIME_NONE;
    desc = g_strdup_printf("nvurisrcbin name=src uri=%s file-loop=%s ! "
                           "fakesink name=sink sync=false",
                           uri, loop ? "true" : "false");
    r->pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    if (!r->pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return FALSE;
    }
    r->src = gst_bin_get_by_name(GST_BIN(r->pipe), "src");
    sink = gst_bin_get_by_name(GST_BIN(r->pipe), "sink");
    r->sinkpad = gst_element_get_static_pad(sink, "sink");
    gst_object_unref(sink);
    gst_pad_add_probe(r->sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, &r->count, NULL);
    r->bus = gst_element_get_bus(r->pipe);
    return gst_element_set_state(r->pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
}

static void run_stop(Run *r)
{
    if (r->pipe)
        gst_element_set_state(r->pipe, GST_STATE_NULL);
    if (r->bus)
        gst_object_unref(r->bus);
    if (r->sinkpad)
        gst_object_unref(r->sinkpad);
    if (r->src)
        gst_object_unref(r->src);
    if (r->pipe)
        gst_object_unref(r->pipe);
}

static void report_error(GstMessage *msg, const char *what)
{
    GError *e = NULL;
    gchar *dbg = NULL;

    gst_message_parse_error(msg, &e, &dbg);
    fprintf(stderr, "%s: %s (%s)\n", what, e ? e->message : "?", dbg ? dbg : "");
    g_clear_error(&e);
    g_free(dbg);
}

/* vsrc_0 format must be one the vsrc_%u template advertises. */
static gboolean vsrc_format_in_template(GstElement *src)
{
    static const char *k_fmts[] = {"I420", "NV12", "P010_10LE", "BGRx", "RGBA", "GRAY8"};
    GstPad *vsrc = gst_element_get_static_pad(src, "vsrc_0");
    GstCaps *caps;
    const gchar *fmt;
    gboolean ok = FALSE;
    size_t i;

    if (!vsrc)
        return FALSE;
    caps = gst_pad_get_current_caps(vsrc);
    gst_object_unref(vsrc);
    if (!caps)
        return FALSE;
    fmt = gst_structure_get_string(gst_caps_get_structure(caps, 0), "format");
    for (i = 0; fmt && i < G_N_ELEMENTS(k_fmts); i++)
        ok = ok || strcmp(fmt, k_fmts[i]) == 0;
    printf("vsrc_0 format=%s\n", fmt ? fmt : "?");
    gst_caps_unref(caps);
    return ok;
}

static void test_single_pass(const char *uri, const char *label)
{
    Run r;
    GstMessage *msg;
    gchar *what = g_strdup_printf("%s file-loop=false", label);

    CHECK(run_start(&r, uri, FALSE), "PLAYING (no loop)");
    msg = gst_bus_timed_pop_filtered(r.bus, 20 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        report_error(msg, what);
        g_fail++;
    }
    else {
        CHECK(msg != NULL, "EOS after one pass");
        printf("%s: buffers=%u\n", what, r.count.buffers);
        CHECK(r.count.buffers == NUM_FRAMES, "exactly one pass of frames");
        CHECK(r.src && vsrc_format_in_template(r.src), "vsrc_0 format in vsrc_%u template");
    }
    if (msg)
        gst_message_unref(msg);
    run_stop(&r);
    g_free(what);
}

static void test_loop(const char *uri)
{
    Run r;
    GstMessage *msg = NULL;
    gint64 deadline = g_get_monotonic_time() + 20 * G_TIME_SPAN_SECOND;

    CHECK(run_start(&r, uri, TRUE), "PLAYING (file-loop)");
    while ((guint)g_atomic_int_get(&r.count.buffers) < LOOP_TARGET &&
           g_get_monotonic_time() < deadline) {
        msg = gst_bus_timed_pop_filtered(r.bus, 50 * GST_MSECOND,
                                         GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        if (msg)
            break;
    }
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        report_error(msg, "file-loop=true");
        g_fail++;
    }
    CHECK(!(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS), "file-loop=true posts no EOS");
    printf("file-loop=true: buffers=%u (want >= %d)\n", r.count.buffers, LOOP_TARGET);
    CHECK(r.count.buffers >= LOOP_TARGET, "file-loop=true delivers more than two passes");
    CHECK(!r.count.pts_backwards, "PTS monotonic across loop wrap");
    if (msg)
        gst_message_unref(msg);
    run_stop(&r);
}

int main(int argc, char **argv)
{
    static const char *k_formats[] = {"I420", "Y42B", "Y444"};
    gchar *tmpdir;
    GError *err = NULL;
    size_t i;

    gst_init(&argc, &argv);

    if (!have_factory("nvurisrcbin")) {
        printf("SKIP nvurisrcbin factory missing (GST_PLUGIN_PATH?)\n");
        return 0;
    }
    if (!have_factory("uridecodebin") || !have_factory("videotestsrc") ||
        !have_factory("theoraenc") || !have_factory("theoradec") || !have_factory("oggmux") ||
        !have_factory("oggdemux")) {
        printf("SKIP needs gst-plugins-base (uridecodebin, videotestsrc, theora, ogg)\n");
        return 0;
    }
    tmpdir = g_dir_make_tmp("nvurisrcloopXXXXXX", &err);
    if (!tmpdir) {
        printf("SKIP cannot create temp dir: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 0;
    }

    for (i = 0; i < G_N_ELEMENTS(k_formats); i++) {
        gchar *name = g_strdup_printf("clip_%s.ogv", k_formats[i]);
        gchar *path = g_build_filename(tmpdir, name, NULL);
        gchar *uri;

        if (!make_clip(path, k_formats[i])) {
            fprintf(stderr, "FAIL cannot encode %s Theora clip\n", k_formats[i]);
            g_fail++;
        }
        else {
            uri = gst_filename_to_uri(path, NULL);
            test_single_pass(uri, k_formats[i]);
            if (i == 0)
                test_loop(uri);
            g_free(uri);
            unlink(path);
        }
        g_free(path);
        g_free(name);
    }
    rmdir(tmpdir);
    g_free(tmpdir);

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvurisrcbin loop/format ok\n");
    return 0;
}
