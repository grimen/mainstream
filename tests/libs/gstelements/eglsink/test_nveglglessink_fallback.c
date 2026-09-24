/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * A display environment variable is not proof of a working compositor.
 * A portable sink must still run a finite CPU pipeline when Wayland cannot
 * be reached, and subsequent pipelines must remain usable.
 */
#include <gst/gst.h>
#include <stdio.h>

#include "gstnveglglessink.h"

static int run_once(void)
{
    GError *error = NULL;
    GstElement *pipeline = gst_parse_launch(
        "videotestsrc num-buffers=4 ! video/x-raw,format=NV12,width=32,height=32 ! "
        "nveglglessink name=video_sink sync=false", &error);
    if (!pipeline || error) {
        fprintf(stderr, "pipeline parse failed: %s\n", error ? error->message : "unknown");
        g_clear_error(&error);
        if (pipeline)
            gst_object_unref(pipeline);
        return 1;
    }

    GstStateChangeReturn state = gst_element_set_state(pipeline, GST_STATE_PLAYING);
    GstElement *wrapper = gst_bin_get_by_name(GST_BIN(pipeline), "video_sink");
    GstElement *backend = wrapper ? gst_bin_get_by_name(GST_BIN(wrapper), "vsink") : NULL;
    GstElementFactory *factory = backend ? gst_element_get_factory(backend) : NULL;
    gboolean fake_backend = factory &&
        g_strcmp0(gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)), "fakesink") == 0;
    if (!fake_backend)
        fprintf(stderr, "expected fakesink when no local display socket is reachable\n");
    if (backend)
        gst_object_unref(backend);
    if (wrapper)
        gst_object_unref(wrapper);
    GstBus *bus = gst_element_get_bus(pipeline);
    GstMessage *message = gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND,
                                                     GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    int failed = !fake_backend || state == GST_STATE_CHANGE_FAILURE || !message ||
                 GST_MESSAGE_TYPE(message) != GST_MESSAGE_EOS;
    if (message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
        GError *bus_error = NULL;
        gchar *debug = NULL;
        gst_message_parse_error(message, &bus_error, &debug);
        fprintf(stderr, "pipeline failed: %s (%s)\n",
                bus_error ? bus_error->message : "unknown", debug ? debug : "");
        g_clear_error(&bus_error);
        g_free(debug);
    }
    if (message)
        gst_message_unref(message);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(pipeline);
    return failed;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (!gst_nv_eglglessink_register(NULL))
        return 1;
    /* Deliberately advertise an unavailable compositor. */
    g_unsetenv("DISPLAY");
    g_setenv("XDG_RUNTIME_DIR", g_get_tmp_dir(), TRUE);
    g_setenv("WAYLAND_DISPLAY", "mainstream-test-no-such-wayland-socket", TRUE);
    if (run_once() || run_once())
        return 1;
    g_unsetenv("WAYLAND_DISPLAY");
    g_setenv("DISPLAY", ":29128", TRUE);
    if (run_once())
        return 1;
    g_setenv("DISPLAY", "", TRUE);
    if (run_once())
        return 1;
    return 0;
}
