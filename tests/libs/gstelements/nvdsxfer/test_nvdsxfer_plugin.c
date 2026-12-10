/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * The nvdsxfer plugin module, loaded the way gst-launch / gst-inspect load
 * it, provides the DS factory "nvdsxfer" (DS 9.1 Gst-nvdsxfer page): a
 * GstBaseTransform with always sink/src pads. argv[1] is the module path.
 * This binary does not link the element, so the module alone registers it.
 */
#include <stdio.h>

#include <gst/gst.h>
#include <gst/base/gstbasetransform.h>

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
    GError *err = NULL;
    GstPlugin *plugin;
    GstElement *e;
    gst_init(&argc, &argv);
    if (argc < 2) {
        fprintf(stderr, "usage: %s <gstnvdsxfer module>\n", argv[0]);
        return 2;
    }
    plugin = gst_plugin_load_file(argv[1], &err);
    CHECK(plugin != NULL, err ? err->message : "plugin load");
    g_clear_error(&err);
    if (plugin) {
        CHECK(g_strcmp0(gst_plugin_get_name(plugin), "nvdsxfer") == 0, "plugin name nvdsxfer");
        gst_object_unref(plugin);
    }
    e = gst_element_factory_make("nvdsxfer", NULL);
    CHECK(e != NULL, "module registers factory nvdsxfer");
    if (e) {
        GstPad *sink = gst_element_get_static_pad(e, "sink");
        GstPad *src = gst_element_get_static_pad(e, "src");
        CHECK(GST_IS_BASE_TRANSFORM(e), "nvdsxfer is a GstBaseTransform");
        CHECK(sink && src, "sink and src pads");
        if (sink)
            gst_object_unref(sink);
        if (src)
            gst_object_unref(src);
        gst_object_unref(e);
    }
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvdsxfer_plugin: all checks passed\n");
    return 0;
}
