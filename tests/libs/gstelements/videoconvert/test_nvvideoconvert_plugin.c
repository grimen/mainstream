/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * The nvvideoconvert plugin module as applications load it: a GStreamer
 * plugin named "nvvideoconvert" providing the "nvvideoconvert" element
 * (Gst-nvvideoconvert docs), plus the diagnostic counters that
 * mainstream-app and the perf tools look up by symbol name.
 */
#include <dlfcn.h>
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
    gst_init(&argc, &argv);
    GError *err = NULL;
    GstPlugin *plugin = gst_plugin_load_file(NVVIDEOCONVERT_PLUGIN, &err);
    CHECK(plugin != NULL, err ? err->message : "load plugin");
    g_clear_error(&err);
    if (!plugin)
        return 1;
    CHECK(g_strcmp0(gst_plugin_get_name(plugin), "nvvideoconvert") == 0, "plugin name");

    GstElementFactory *f = gst_element_factory_find("nvvideoconvert");
    CHECK(f != NULL, "factory nvvideoconvert");
    if (f) {
        const gchar *klass = gst_element_factory_get_metadata(f, GST_ELEMENT_METADATA_KLASS);
        CHECK(klass && strstr(klass, "Converter") && strstr(klass, "Video"),
              "classified as a video converter");
        CHECK(gst_element_factory_get_num_pad_templates(f) == 2, "one sink and one src template");
        GstElement *e = gst_element_factory_create(f, NULL);
        CHECK(e && g_type_is_a(G_OBJECT_TYPE(e), g_type_from_name("GstBaseTransform")),
              "element is a base transform");
        CHECK(e && g_object_class_find_property(G_OBJECT_GET_CLASS(e), "flip-method"),
              "flip-method property");
        if (e)
            gst_object_unref(e);
        gst_object_unref(f);
    }

    void *mod = dlopen(NVVIDEOCONVERT_PLUGIN, RTLD_NOW | RTLD_NOLOAD);
    CHECK(mod != NULL, "plugin module resident");
    if (mod) {
        typedef guint64 (*Counter)(void);
        Counter direct = (Counter)dlsym(mod, "gst_nv_convert_va_direct_import_count");
        Counter bridge = (Counter)dlsym(mod, "gst_nv_convert_va_host_bridge_count");
        CHECK(direct && bridge, "VA import counters exported");
        if (direct && bridge)
            CHECK(direct() == 0 && bridge() == 0, "counters start at zero");
        dlclose(mod);
    }
    gst_object_unref(plugin);
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvvideoconvert plugin: all checks passed\n");
    return 0;
}
