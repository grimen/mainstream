/* SPDX-License-Identifier: Apache-2.0 */
/* Load MODULE plugins from the build tree and factory-make DS element names. */
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

#ifndef GST_PLUGIN_DIR
#define GST_PLUGIN_DIR "."
#endif

static int g_fail;
#define CHECK(c, m)                                                                                \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, m);                            \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static void try_load(const char *name)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s.so", GST_PLUGIN_DIR, name);
    GError *err = NULL;
    GstPlugin *p = gst_plugin_load_file(path, &err);
    if (!p) {
        fprintf(stderr, "load %s: %s\n", path, err ? err->message : "?");
        g_clear_error(&err);
        g_fail++;
        return;
    }
    gst_object_unref(p);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    try_load("gstnvvideoconvert");
    try_load("gstnvmultistream");
    try_load("gstnvdsosd");
    try_load("gstnvv4l2enc");
    try_load("gstnvv4l2dec");
    try_load("gstnvinfer");
    try_load("gstnvinferserver");
    try_load("gstnvtracker");
    try_load("gstnveglglessink");
    try_load("gstnvimage");
    static const char *names[] = {
        "nvvideoconvert", "nvstreammux",   "nvstreamdemux", "nvdsosd",
        "nvv4l2h264enc",  "nvv4l2h265enc", "nvv4l2h26xenc", "nvv4l2decoder",
        "nvinfer",        "nvinferserver", "nvtracker",     "nveglglessink",
        "nvjpegdec",      "nvjpegenc",     "nvimagedec",    "nvimageenc"};
    for (int i = 0; i < 16; i++) {
        GstElement *e = gst_element_factory_make(names[i], NULL);
        CHECK(e != NULL, names[i]);
        if (e)
            gst_object_unref(e);
    }

    GError *err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=8 pattern=ball ! "
                         "video/x-raw,format=NV12,width=320,height=240,framerate=30/1 ! "
                         "nvvideoconvert ! nvstreammux name=mux batch-size=1 width=320 height=240 "
                         "batched-push-timeout=40000 mux.sink_0 mux. ! nvinfer ! nvdsosd ! "
                         "nvvideoconvert ! fakesink sync=false",
                         &err);
    CHECK(pipe != NULL, "parse mux+osd pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
    }
    else {
        GstBus *bus = gst_element_get_bus(pipe);
        GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
        CHECK(sr != GST_STATE_CHANGE_FAILURE, "mux+osd PLAYING");
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 15 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
        CHECK(msg != NULL, "mux+osd got EOS or error");
        if (msg) {
            if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
                GError *e = NULL;
                gchar *dbg = NULL;
                gst_message_parse_error(msg, &e, &dbg);
                fprintf(stderr, "mux+osd error: %s (%s)\n", e ? e->message : "?", dbg ? dbg : "");
                g_clear_error(&e);
                g_free(dbg);
                CHECK(0, "mux+osd EOS");
            }
            else {
                CHECK(GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "mux+osd EOS");
            }
            gst_message_unref(msg);
        }
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }

    if (g_fail) {
        fprintf(stderr, "%d failed\n", g_fail);
        return 1;
    }
    printf("gst_plugins: all elements loadable\n");
    return 0;
}
