/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Plugin-module contract: the built gstnvdsudp module loads as a GStreamer
 * plugin named "nvdsudp" and provides the DS element names nvdsudpsrc and
 * nvdsudpsink (DS 9.1 plugin docs), at PRIMARY rank, usable in gst-launch
 * syntax. The module path comes from CMake (argv[1]); this binary does not
 * link the element library, so every element comes from the module.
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

static void check_feature(GstPlugin *plugin, const char *name, const char *pad,
                          GstElementFlags flag)
{
    GstElementFactory *f = gst_element_factory_find(name);
    GstElement *e;
    GstPad *p;

    CHECK(f != NULL, name);
    if (!f)
        return;
    CHECK(g_strcmp0(gst_plugin_feature_get_plugin_name(GST_PLUGIN_FEATURE(f)),
                    gst_plugin_get_name(plugin)) == 0,
          "feature belongs to the loaded nvdsudp plugin");
    CHECK(gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY, "rank PRIMARY");
    e = gst_element_factory_create(f, NULL);
    CHECK(e != NULL, "factory creates an element");
    if (e) {
        CHECK(GST_OBJECT_FLAG_IS_SET(e, flag), "source/sink flag");
        p = gst_element_get_static_pad(e, pad);
        CHECK(p != NULL, "always pad present");
        if (p)
            gst_object_unref(p);
        gst_object_unref(e);
    }
    gst_object_unref(f);
}

int main(int argc, char **argv)
{
    GError *err = NULL;
    GstPlugin *plugin;
    GstElement *pipe;

    gst_init(&argc, &argv);
    if (argc < 2) {
        fprintf(stderr, "usage: %s <gstnvdsudp module>\n", argv[0]);
        return 2;
    }
    plugin = gst_plugin_load_file(argv[1], &err);
    CHECK(plugin != NULL, err ? err->message : "plugin load");
    g_clear_error(&err);
    if (!plugin)
        return 1;
    CHECK(strcmp(gst_plugin_get_name(plugin), "nvdsudp") == 0, "plugin name nvdsudp");
    check_feature(plugin, "nvdsudpsrc", "src", GST_ELEMENT_FLAG_SOURCE);
    check_feature(plugin, "nvdsudpsink", "sink", GST_ELEMENT_FLAG_SINK);

    pipe = gst_parse_launch("nvdsudpsrc port=0 address=127.0.0.1 ! nvdsudpsink host=127.0.0.1 "
                            "port=9 sync=false",
                            &err);
    CHECK(pipe != NULL, err ? err->message : "gst-launch syntax");
    g_clear_error(&err);
    if (pipe)
        gst_object_unref(pipe);
    gst_object_unref(plugin);

    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsudp plugin module ok\n");
    return 0;
}
