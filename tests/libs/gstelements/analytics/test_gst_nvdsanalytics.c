/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <dlfcn.h>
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

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    char path[512];
    snprintf(path, sizeof path, "%s/gstnvdsanalytics.so", GST_PLUGIN_DIR);
    if (argc > 1 && strcmp(argv[1], "static") == 0) {
        void *dl = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        CHECK(dl != NULL, "dlopen gstnvdsanalytics");
        if (dl) {
            void (*reg)(void) = (void (*)(void))dlsym(dl, "gst_plugin_nvdsanalytics_register");
            CHECK(reg != NULL, "gst_plugin_nvdsanalytics_register symbol");
            if (reg)
                reg();
        }
        GstPlugin *sp = gst_registry_find_plugin(gst_registry_get(), "nvdsanalytics");
        CHECK(sp != NULL, "static nvdsanalytics plugin registered");
        if (sp)
            gst_object_unref(sp);
        if (g_fail)
            return 1;
        printf("gst nvdsanalytics static: ok\n");
        return 0;
    }
    GError *err = NULL;
    GstPlugin *p = gst_plugin_load_file(path, &err);
    CHECK(p != NULL, "load plugin");
    if (!p) {
        fprintf(stderr, "%s\n", err ? err->message : "?");
        g_clear_error(&err);
        return 1;
    }
    gst_object_unref(p);

    GstElement *e = gst_element_factory_make("nvdsanalytics", "a");
    CHECK(e != NULL, "factory nvdsanalytics");
    guint uid = 0;
    gboolean en = FALSE;
    g_object_get(e, "unique-id", &uid, "enable", &en, NULL);
    CHECK(uid == 17, "default unique-id");
    CHECK(en == TRUE, "default enable");
    g_object_set(e, "unique-id", 42, NULL);
    g_object_get(e, "unique-id", &uid, NULL);
    CHECK(uid == 42, "set unique-id");
    gst_object_unref(e);

    err = NULL;
    GstElement *pipe =
        gst_parse_launch("videotestsrc num-buffers=4 pattern=ball ! "
                         "video/x-raw,format=RGBA,width=160,height=120,framerate=30/1 ! "
                         "nvdsanalytics unique-id=3 ! fakesink sync=false",
                         &err);
    CHECK(pipe != NULL, "parse pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
    }
    else {
        GstBus *bus = gst_element_get_bus(pipe);
        GstStateChangeReturn sr = gst_element_set_state(pipe, GST_STATE_PLAYING);
        CHECK(sr != GST_STATE_CHANGE_FAILURE, "PLAYING");
        GstMessage *msg =
            gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
        CHECK(msg != NULL, "EOS or error");
        if (msg) {
            CHECK(GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "got EOS");
            gst_message_unref(msg);
        }
        gst_element_set_state(pipe, GST_STATE_NULL);
        gst_object_unref(bus);
        gst_object_unref(pipe);
    }
    if (g_fail) {
        fprintf(stderr, "%d FAIL\n", g_fail);
        return 1;
    }
    printf("gst nvdsanalytics: ok\n");
    return 0;
}
