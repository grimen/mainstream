/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * The built gst-plugins module is what gst-inspect-1.0 and DeepStream apps
 * load: the "nvmultistreamtiler" plugin provides the nvmultistreamtiler
 * element. Runs in its own process because the unit test links the element
 * statically and a second GType registration would clash.
 */
#include <stdio.h>

#include <gst/gst.h>

int main(int argc, char **argv)
{
    GError *err = NULL;
    int fail = 0;
    gst_init(&argc, &argv);
    GstPlugin *plugin = gst_plugin_load_file(TILER_PLUGIN_PATH, &err);
    if (!plugin) {
        fprintf(stderr, "FAIL load %s: %s\n", TILER_PLUGIN_PATH, err ? err->message : "?");
        g_clear_error(&err);
        return 1;
    }
    if (g_strcmp0(gst_plugin_get_name(plugin), "nvmultistreamtiler") != 0) {
        fprintf(stderr, "FAIL plugin name %s\n", gst_plugin_get_name(plugin));
        fail++;
    }
    GstElement *e = gst_element_factory_make("nvmultistreamtiler", NULL);
    if (!e) {
        fprintf(stderr, "FAIL plugin provides nvmultistreamtiler\n");
        fail++;
    }
    else {
        guint w = 0;
        g_object_get(e, "width", &w, NULL);
        if (w != 1280) {
            fprintf(stderr, "FAIL loaded element width default %u\n", w);
            fail++;
        }
        gst_object_unref(e);
    }
    gst_object_unref(plugin);
    if (fail)
        return 1;
    printf("nvmultistreamtiler plugin: all checks passed\n");
    return 0;
}
