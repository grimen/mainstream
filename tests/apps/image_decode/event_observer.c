/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

GstElement *__real_gst_element_factory_make(const gchar *, const gchar *);

static void on_child(GstChildProxy *proxy, GObject *object, gchar *name, gpointer unused)
{
    const gchar *factory = "";
    (void)proxy;
    (void)unused;
    if (GST_IS_ELEMENT(object)) {
        GstElementFactory *feature = gst_element_get_factory(GST_ELEMENT(object));
        if (feature)
            factory = gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(feature));
        if ((name && g_str_has_prefix(name, "decodebin")) || g_strcmp0(factory, "decodebin") == 0 ||
            g_strcmp0(factory, "nvjpegdec") == 0)
            g_signal_connect(object, "child-added", G_CALLBACK(on_child), NULL);
    }
    if (factory[0] != '\0')
        fprintf(stderr, "IMAGE_DECODE_CHILD name=%s factory=%s\n", name ? name : "?", factory);
}

GstElement *__wrap_gst_element_factory_make(const gchar *factory, const gchar *name)
{
    GstElement *element = __real_gst_element_factory_make(factory, name);
    if (!element || !factory)
        return element;
    if (strcmp(factory, "uridecodebin") == 0)
        g_signal_connect(element, "child-added", G_CALLBACK(on_child), NULL);
    return element;
}
