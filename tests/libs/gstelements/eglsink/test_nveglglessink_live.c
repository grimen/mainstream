/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Live display contract for PARITY #350. A connected Wayland or X11 display
 * must select a graphical backend and consume a finite NV12 video stream.
 * MAINSTREAM_REQUIRE_AMD=1 enables this exclusive hardware gate. Missing
 * display/backend is then a failure; CPU CI skips this test.
 */
#include <gst/gst.h>
#include <stdio.h>

static gboolean have_display(void)
{
    const gchar *wayland = g_getenv("WAYLAND_DISPLAY");
    const gchar *x11 = g_getenv("DISPLAY");
    return (wayland && *wayland) || (x11 && *x11);
}

static gboolean have_factory(const gchar *name)
{
    GstElementFactory *factory = gst_element_factory_find(name);
    if (!factory)
        return FALSE;
    gst_object_unref(factory);
    return TRUE;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    gboolean strict = g_strcmp0(g_getenv("MAINSTREAM_REQUIRE_AMD"), "1") == 0;
    if (!strict) {
        puts("SKIP live display gate requires MAINSTREAM_REQUIRE_AMD=1");
        return 0;
    }
    if (!have_display() || !have_factory("videotestsrc") || !have_factory("nveglglessink")) {
        fputs("FAIL live display or required factory unavailable\n", stderr);
        return 1;
    }

    GError *error = NULL;
    GstElement *pipeline =
        gst_parse_launch("videotestsrc num-buffers=8 pattern=ball ! "
                         "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! "
                         "nveglglessink name=video_sink sync=false",
                         &error);
    if (!pipeline || error) {
        fprintf(stderr, "FAIL pipeline parse: %s\n", error ? error->message : "unknown");
        g_clear_error(&error);
        if (pipeline)
            gst_object_unref(pipeline);
        return 1;
    }

    GstBus *bus = gst_element_get_bus(pipeline);
    GstStateChangeReturn state = gst_element_set_state(pipeline, GST_STATE_PLAYING);
    GstElement *wrapper = gst_bin_get_by_name(GST_BIN(pipeline), "video_sink");
    GstElement *backend = wrapper ? gst_bin_get_by_name(GST_BIN(wrapper), "vsink") : NULL;
    GstElementFactory *factory = backend ? gst_element_get_factory(backend) : NULL;
    const gchar *backend_name =
        factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : NULL;
    gboolean graphical = backend_name && (g_strcmp0(backend_name, "waylandsink") == 0 ||
                                          g_strcmp0(backend_name, "glimagesink") == 0);
    gchar *selected_backend = g_strdup(backend_name);
    if (!graphical)
        fprintf(stderr, "FAIL expected graphical backend, got %s\n",
                backend_name ? backend_name : "none");

    GstMessage *message =
        gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    gboolean eos = message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
    if (message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
        GError *bus_error = NULL;
        gchar *debug = NULL;
        gst_message_parse_error(message, &bus_error, &debug);
        fprintf(stderr, "FAIL display pipeline: %s (%s)\n",
                bus_error ? bus_error->message : "unknown", debug ? debug : "");
        g_clear_error(&bus_error);
        g_free(debug);
    }
    else if (!eos)
        fputs("FAIL display pipeline did not reach EOS\n", stderr);

    if (message)
        gst_message_unref(message);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_element_get_state(pipeline, NULL, NULL, 5 * GST_SECOND);
    if (backend)
        gst_object_unref(backend);
    if (wrapper)
        gst_object_unref(wrapper);
    gst_object_unref(bus);
    gst_object_unref(pipeline);

    if (state == GST_STATE_CHANGE_FAILURE || !graphical || !eos) {
        g_free(selected_backend);
        return 1;
    }
    printf("nveglglessink live: %s backend reached EOS\n", selected_backend);
    g_free(selected_backend);
    return 0;
}
