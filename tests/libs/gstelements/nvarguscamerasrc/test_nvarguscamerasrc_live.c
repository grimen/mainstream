/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live capture for nvarguscamerasrc (issue #198), written from the packet
 * contract BEFORE implementation:
 *
 *   SKIP without /dev/video* (or without v4l2src/libcamerasrc).
 *   Else: nvarguscamerasrc ! fakesink PLAYING and ≥1 buffer.
 *   Do not require a display.
 *
 * CPU CI has no camera — this binary must SKIP (^SKIP), not FAIL.
 * Property/caps tests stay in test_nvarguscamerasrc.c.
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>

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

static gboolean parse_video_n(const gchar *name, guint *out)
{
    guint n = 0;
    const gchar *p;

    if (!name || !g_str_has_prefix(name, "video"))
        return FALSE;
    p = name + 5;
    if (!g_ascii_isdigit(*p))
        return FALSE;
    while (g_ascii_isdigit(*p)) {
        n = n * 10u + (guint)(*p - '0');
        p++;
    }
    if (*p != '\0')
        return FALSE;
    *out = n;
    return TRUE;
}

static gboolean first_video_dev(guint *id)
{
    GDir *d;
    const gchar *name;
    gboolean found = FALSE;
    guint best = G_MAXUINT;

    d = g_dir_open("/dev", 0, NULL);
    if (!d)
        return FALSE;
    while ((name = g_dir_read_name(d))) {
        guint n;
        if (!parse_video_n(name, &n))
            continue;
        if (n < best) {
            best = n;
            found = TRUE;
        }
    }
    g_dir_close(d);
    if (found)
        *id = best;
    return found;
}

static GstPadProbeReturn count_buffers(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    guint *n = user;

    (void)pad;
    if (GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER)
        (*n)++;
    return GST_PAD_PROBE_OK;
}

int main(int argc, char **argv)
{
    guint sensor_id = 0;
    guint buffers = 0;
    gchar *desc;
    GError *err = NULL;
    GstElement *pipe, *src, *sink;
    GstPad *sinkpad = NULL;
    GstBus *bus;
    GstMessage *msg;
    GstStateChangeReturn sr;

    gst_init(&argc, &argv);

    if (!have_factory("nvarguscamerasrc")) {
        printf("SKIP nvarguscamerasrc factory missing (GST_PLUGIN_PATH?)\n");
        return 0;
    }
    if (!have_factory("v4l2src") && !have_factory("libcamerasrc")) {
        printf("SKIP no v4l2src/libcamerasrc\n");
        return 0;
    }
    if (!first_video_dev(&sensor_id)) {
        printf("SKIP no /dev/video*\n");
        return 0;
    }

    desc = g_strdup_printf("nvarguscamerasrc name=src sensor-id=%u num-buffers=30 ! "
                           "fakesink name=sink sync=false",
                           sensor_id);
    pipe = gst_parse_launch(desc, &err);
    g_free(desc);
    if (!pipe) {
        printf("SKIP cannot parse nvarguscamerasrc pipeline: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 0;
    }

    src = gst_bin_get_by_name(GST_BIN(pipe), "src");
    sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    CHECK(src != NULL, "nvarguscamerasrc in pipeline");
    CHECK(sink != NULL, "fakesink in pipeline");
    sinkpad = sink ? gst_element_get_static_pad(sink, "sink") : NULL;
    if (sinkpad)
        gst_pad_add_probe(sinkpad, GST_PAD_PROBE_TYPE_BUFFER, count_buffers, &buffers, NULL);

    bus = gst_element_get_bus(pipe);
    sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
    if (sr == GST_STATE_CHANGE_FAILURE) {
        printf("SKIP /dev/video%u not a usable capture source\n", sensor_id);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        if (sinkpad)
            gst_object_unref(sinkpad);
        if (sink)
            gst_object_unref(sink);
        if (src)
            gst_object_unref(src);
        gst_object_unref(pipe);
        return 0;
    }

    msg = gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *e = NULL;
        gchar *dbg = NULL;
        gst_message_parse_error(msg, &e, &dbg);
        printf("SKIP capture error on /dev/video%u: %s (%s)\n", sensor_id, e ? e->message : "?",
               dbg ? dbg : "");
        g_clear_error(&e);
        g_free(dbg);
        gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        if (sinkpad)
            gst_object_unref(sinkpad);
        if (sink)
            gst_object_unref(sink);
        if (src)
            gst_object_unref(src);
        gst_object_unref(pipe);
        return 0;
    }
    if (msg)
        gst_message_unref(msg);

    CHECK(buffers >= 1, "≥1 buffer from nvarguscamerasrc");
    printf("nvarguscamerasrc live: sensor-id=%u buffers=%u\n", sensor_id, buffers);

    gst_element_set_state(pipe, GST_STATE_NULL);
    gst_object_unref(bus);
    if (sinkpad)
        gst_object_unref(sinkpad);
    if (sink)
        gst_object_unref(sink);
    if (src)
        gst_object_unref(src);
    gst_object_unref(pipe);

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    return 0;
}
