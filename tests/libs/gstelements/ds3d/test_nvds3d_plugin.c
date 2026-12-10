/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * The nvds3d plugin module, loaded the way GStreamer loads any plugin file,
 * provides the DeepStream DS3D elements nvds3dfilter, nvds3dbridge and
 * nvds3dmixer. This binary does not link the elements itself.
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

int main(int argc, char **argv)
{
    static const char *names[] = {"nvds3dfilter", "nvds3dbridge", "nvds3dmixer"};
    GError *err = NULL;
    GstPlugin *plugin;
    guint i;

    gst_init(&argc, &argv);
    if (argc < 2) {
        fprintf(stderr, "usage: %s <gstnvds3d.so>\n", argv[0]);
        return 2;
    }
    plugin = gst_plugin_load_file(argv[1], &err);
    CHECK(plugin != NULL, err ? err->message : "load plugin");
    g_clear_error(&err);
    if (!plugin)
        return 1;
    CHECK(strcmp(gst_plugin_get_name(plugin), "nvds3d") == 0, "plugin name nvds3d");
    for (i = 0; i < G_N_ELEMENTS(names); i++) {
        GstElementFactory *f = gst_element_factory_find(names[i]);
        GstElement *e;
        CHECK(f != NULL, names[i]);
        if (!f)
            continue;
        CHECK(strcmp(gst_plugin_feature_get_plugin_name(GST_PLUGIN_FEATURE(f)), "nvds3d") == 0,
              "factory belongs to nvds3d");
        e = gst_element_factory_create(f, NULL);
        CHECK(e != NULL, "create element from plugin");
        if (e)
            gst_object_unref(e);
        gst_object_unref(f);
    }
    gst_object_unref(plugin);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvds3d plugin: all checks passed\n");
    return 0;
}
