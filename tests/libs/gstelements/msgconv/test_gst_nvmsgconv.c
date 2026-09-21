/* SPDX-License-Identifier: Apache-2.0 */
#include <gst/gst.h>
#include <stdio.h>

#include "nvdsmeta_schema.h"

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
    snprintf(path, sizeof path, "%s/gstnvmsgconv.so", GST_PLUGIN_DIR);
    GError *err = NULL;
    GstPlugin *pl = gst_plugin_load_file(path, &err);
    CHECK(pl != NULL, "load plugin");
    if (!pl) {
        fprintf(stderr, "%s\n", err ? err->message : "?");
        return 1;
    }
    gst_object_unref(pl);
    GstElement *e = gst_element_factory_make("nvmsgconv", "m");
    CHECK(e != NULL, "factory");
    gboolean dummy = FALSE;
    gint payload_type = -1;
    g_object_set(e, "dummy-payload", TRUE, "unique-id", 9, NULL);
    g_object_get(e, "dummy-payload", &dummy, "payload-type", &payload_type, NULL);
    CHECK(dummy == TRUE, "dummy-payload");
    CHECK(payload_type == NVDS_PAYLOAD_DEEPSTREAM_MINIMAL, "default payload-type MINIMAL");
    g_object_set(e, "payload-type", NVDS_PAYLOAD_DEEPSTREAM_PROTOBUF, NULL);
    g_object_get(e, "payload-type", &payload_type, NULL);
    CHECK(payload_type == NVDS_PAYLOAD_DEEPSTREAM_PROTOBUF, "payload-type protobuf");
    gst_object_unref(e);

    err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=4 pattern=ball ! "
                         "video/x-raw,format=NV12,width=64,height=64,framerate=30/1 ! "
                         "nvmsgconv dummy-payload=true ! fakesink sync=false",
                         &err);
    CHECK(pipe != NULL, "parse");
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
    printf("gst nvmsgconv: ok\n");
    return 0;
}
