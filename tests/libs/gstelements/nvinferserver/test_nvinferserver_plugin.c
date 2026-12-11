/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * The built gst-plugins/gstnvinferserver.so is a GStreamer plugin named
 * nvinferserver that registers the nvinferserver element (DS 9.1 plugin
 * and element name). Only GStreamer is linked here, not the element code.
 * With "static", an application that links the plugin registers it through
 * GST_PLUGIN_DEFINE's gst_plugin_nvinferserver_register().
 */
#include <dlfcn.h>
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    GError *err = NULL;
    GstPlugin *plugin;
    GstElement *e;
    int fail = 0;
    gst_init(&argc, &argv);
    if (argc > 1 && strcmp(argv[1], "static") == 0) {
        void *dl = dlopen(NVINFERSERVER_PLUGIN, RTLD_NOW | RTLD_LOCAL);
        void (*reg)(void) =
            dl ? (void (*)(void))dlsym(dl, "gst_plugin_nvinferserver_register") : NULL;
        GstElementFactory *f;
        if (!reg) {
            fprintf(stderr, "FAIL gst_plugin_nvinferserver_register not exported\n");
            return 1;
        }
        reg();
        plugin = gst_registry_find_plugin(gst_registry_get(), "nvinferserver");
        f = gst_element_factory_find("nvinferserver");
        if (!plugin || gst_plugin_get_filename(plugin) != NULL || !f) {
            fprintf(stderr, "FAIL static registration\n");
            fail++;
        }
        if (plugin)
            gst_object_unref(plugin);
        if (f)
            gst_object_unref(f);
        if (!fail)
            printf("nvinferserver_plugin static: ok\n");
        return fail ? 1 : 0;
    }
    plugin = gst_plugin_load_file(NVINFERSERVER_PLUGIN, &err);
    if (!plugin) {
        fprintf(stderr, "FAIL load %s: %s\n", NVINFERSERVER_PLUGIN, err ? err->message : "?");
        return 1;
    }
    if (strcmp(gst_plugin_get_name(plugin), "nvinferserver") != 0) {
        fprintf(stderr, "FAIL plugin name %s\n", gst_plugin_get_name(plugin));
        fail++;
    }
    e = gst_element_factory_make("nvinferserver", NULL);
    if (!e) {
        fprintf(stderr, "FAIL nvinferserver element\n");
        fail++;
    }
    else {
        GstElementFactory *f = gst_element_get_factory(e);
        GstPlugin *owner = gst_plugin_feature_get_plugin(GST_PLUGIN_FEATURE(f));
        if (owner != plugin) {
            fprintf(stderr, "FAIL element not from the loaded plugin\n");
            fail++;
        }
        if (owner)
            gst_object_unref(owner);
        gst_object_unref(e);
    }
    gst_object_unref(plugin);
    if (fail)
        return 1;
    printf("nvinferserver_plugin: ok\n");
    return 0;
}
