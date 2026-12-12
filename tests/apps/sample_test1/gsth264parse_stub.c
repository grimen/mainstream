/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * cpu-ci stand-in for GStreamer's h264parse (gst-plugins-bad).
 * Unmodified deepstream_test1_app.c factory-makes "h264parse". Ubuntu cpu-ci
 * may lack gst-plugins-bad; this MODULE registers only if the factory is
 * missing. Keep it off GST_PLUGIN_PATH when the real parser exists —
 * GST_PLUGIN_PATH is scanned first and would steal the factory name.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>
#include "gst_test_stub.h"

#define H264_CAPS                                                                                  \
    "video/x-h264, stream-format=(string){ byte-stream, avc, avc3 }, "                             \
    "alignment=(string){ au, nal }"

typedef struct _GstH264ParseStub {
    GstBaseTransform parent;
} GstH264ParseStub;

typedef struct _GstH264ParseStubClass {
    GstBaseTransformClass parent_class;
} GstH264ParseStubClass;

#define GST_TYPE_H264PARSE_STUB (gst_h264parse_stub_get_type())
G_DEFINE_TYPE(GstH264ParseStub, gst_h264parse_stub, GST_TYPE_BASE_TRANSFORM);

static GstStaticPadTemplate sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(H264_CAPS));

static GstStaticPadTemplate src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(H264_CAPS));

static GstCaps *gst_h264parse_stub_transform_caps(GstBaseTransform *trans, GstPadDirection dir,
                                                  GstCaps *caps, GstCaps *filter)
{
    GstCaps *out;
    guint i;
    (void)trans;
    (void)dir;
    out = gst_caps_copy(caps);
    for (i = 0; i < gst_caps_get_size(out); i++) {
        GstStructure *s = gst_caps_get_structure(out, i);
        if (!gst_structure_has_name(s, "video/x-h264"))
            gst_structure_set_name(s, "video/x-h264");
        if (!gst_structure_has_field(s, "stream-format"))
            gst_structure_set(s, "stream-format", G_TYPE_STRING, "byte-stream", NULL);
        if (!gst_structure_has_field(s, "alignment"))
            gst_structure_set(s, "alignment", G_TYPE_STRING, "au", NULL);
    }
    if (filter) {
        GstCaps *f = gst_caps_intersect_full(out, filter, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(out);
        out = f;
    }
    return out;
}

static void gst_h264parse_stub_class_init(GstH264ParseStubClass *klass)
{
    GstElementClass *el = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *bt = GST_BASE_TRANSFORM_CLASS(klass);

    gst_element_class_set_static_metadata(el, "h264parse (cpu-ci stub)", "Codec/Parser/Video",
                                          "Passthrough h264parse when gst-plugins-bad is absent",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(el, &sink_tmpl);
    gst_element_class_add_static_pad_template(el, &src_tmpl);
    bt->transform_caps = GST_DEBUG_FUNCPTR(gst_h264parse_stub_transform_caps);
    bt->passthrough_on_same_caps = TRUE;
}

static void gst_h264parse_stub_init(GstH264ParseStub *self)
{
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), TRUE);
}

static gboolean plugin_init(GstPlugin *plugin)
{
    if (!mainstream_gst_test_stub_enabled())
        return TRUE;
    GstElementFactory *f = gst_element_factory_find("h264parse");
    if (f) {
        gst_object_unref(f);
        return TRUE;
    }
    return gst_element_register(plugin, "h264parse", GST_RANK_MARGINAL, GST_TYPE_H264PARSE_STUB);
}

#ifndef PACKAGE
#define PACKAGE "mainstream"
#endif
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, h264parse_stub,
                  "cpu-ci h264parse stand-in for unmodified deepstream-test1", plugin_init, "0.1",
                  "BSD", "mainstream", "https://github.com/grimen/mainstream")
