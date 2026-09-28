/* SPDX-License-Identifier: Apache-2.0 */
#include <gst/gst.h>
#include <stdio.h>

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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    char path[512];
    snprintf(path, sizeof path, "%s/gstnvmsgbroker.so", GST_PLUGIN_DIR);
    GError *err = NULL;
    GstPlugin *pl = gst_plugin_load_file(path, &err);
    CHECK(pl != NULL, "load");
    if (!pl) {
        fprintf(stderr, "%s\n", err ? err->message : "?");
        return 1;
    }
    gst_object_unref(pl);
    GstElement *e = gst_element_factory_make("nvmsgbroker", "b");
    CHECK(e != NULL, "factory");
    gboolean dummy = TRUE;
    g_object_get(e, "dummy", &dummy, NULL);
    CHECK(!dummy, "broker sends payload metadata by default");
    CHECK(g_object_class_find_property(G_OBJECT_GET_CLASS(e), "proto-lib") != NULL,
          "DeepStream proto-lib property");
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(e), "proto-lib")) {
        gchar *proto = NULL;
        g_object_set(e, "proto-lib", "file-adapter", NULL);
        g_object_get(e, "proto-lib", &proto, NULL);
        CHECK(g_strcmp0(proto, "file-adapter") == 0, "proto-lib roundtrip");
        g_free(proto);
    }
    gst_object_unref(e);

    err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=3 pattern=ball ! "
                         "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
                         "nvmsgbroker dummy=true conn-str=mem: topic=test ! fakesink",
                         &err);
    /* nvmsgbroker is a sink — cannot ! fakesink after it */
    if (pipe) {
        gst_object_unref(pipe);
        pipe = NULL;
    }
    g_clear_error(&err);
    pipe = gst_parse_launch("videotestsrc num-buffers=3 pattern=ball ! "
                            "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
                            "nvmsgbroker dummy=true conn-str=mem: topic=test",
                            &err);
    CHECK(pipe != NULL, "parse sink pipeline");
    if (pipe) {
        gst_element_set_state(pipe, GST_STATE_PLAYING);
        GstBus *bus = gst_element_get_bus(pipe);
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
        CHECK(msg && GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "EOS");
        if (msg)
            gst_message_unref(msg);
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("gst nvmsgbroker: ok\n");
    return 0;
}
