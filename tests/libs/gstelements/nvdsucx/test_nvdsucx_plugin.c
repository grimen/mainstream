/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * The installed plugin module (what GST_PLUGIN_PATH users such as
 * deepstream-ucx-test load) registers the DS 9.1 factory names: nvdsucx,
 * nvdsucxserversink, nvdsucxclientsink, nvdsucxserversrc, nvdsucxclientsrc.
 * Usage: test_nvdsucx_plugin <path to gstnvdsucx.so>
 */
#include <stdio.h>

#include <gst/gst.h>

int main(int argc, char **argv)
{
    static const char *names[] = {"nvdsucx", "nvdsucxserversink", "nvdsucxclientsink",
                                  "nvdsucxserversrc", "nvdsucxclientsrc"};
    GError *err = NULL;
    GstPlugin *plugin;
    int fail = 0;
    gst_init(&argc, &argv);
    if (argc < 2) {
        fprintf(stderr, "usage: %s <plugin>\n", argv[0]);
        return 1;
    }
    plugin = gst_plugin_load_file(argv[1], &err);
    if (!plugin) {
        fprintf(stderr, "FAIL: load %s: %s\n", argv[1], err ? err->message : "?");
        g_clear_error(&err);
        return 1;
    }
    if (g_strcmp0(gst_plugin_get_name(plugin), "nvdsucx") != 0) {
        fprintf(stderr, "FAIL: plugin name %s\n", gst_plugin_get_name(plugin));
        fail++;
    }
    for (guint i = 0; i < G_N_ELEMENTS(names); i++) {
        GstElement *e = gst_element_factory_make(names[i], NULL);
        GstElementFactory *f = e ? gst_element_get_factory(e) : NULL;
        if (!e || !f || gst_plugin_feature_get_plugin_name(GST_PLUGIN_FEATURE(f)) == NULL ||
            g_strcmp0(gst_plugin_feature_get_plugin_name(GST_PLUGIN_FEATURE(f)), "nvdsucx") != 0) {
            fprintf(stderr, "FAIL: factory %s not provided by the plugin\n", names[i]);
            fail++;
        }
        if (e)
            gst_object_unref(e);
    }
    gst_object_unref(plugin);
    if (!fail)
        puts("nvdsucx_plugin: module registers the DS factory names");
    return fail ? 1 : 0;
}
