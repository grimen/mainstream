/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Test-only nvvideoencfilesinkbin surface. The app's filesink branch needs
 * this factory; GstBaseSink supplies real sync/qos and consumes buffers. */
#include <gst/base/gstbasesink.h>
#include "gst_test_stub.h"

#ifndef PACKAGE
#define PACKAGE "mainstream-rt-source-test"
#endif

typedef struct _RtSink {
    GstBaseSink parent;
    gint container;
    gchar *output_file;
    guint gpu_id;
} RtSink;
typedef struct _RtSinkClass {
    GstBaseSinkClass parent_class;
} RtSinkClass;

G_DEFINE_TYPE(RtSink, rt_sink, GST_TYPE_BASE_SINK)

enum { PROP_0, PROP_CONTAINER, PROP_OUTPUT_FILE, PROP_GPU_ID };

static void rt_sink_set_property(GObject *obj, guint id, const GValue *value, GParamSpec *pspec)
{
    RtSink *self = (RtSink *)obj;
    switch (id) {
        case PROP_CONTAINER:
            self->container = g_value_get_int(value);
            break;
        case PROP_OUTPUT_FILE:
            g_free(self->output_file);
            self->output_file = g_value_dup_string(value);
            break;
        case PROP_GPU_ID:
            self->gpu_id = g_value_get_uint(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static void rt_sink_get_property(GObject *obj, guint id, GValue *value, GParamSpec *pspec)
{
    RtSink *self = (RtSink *)obj;
    switch (id) {
        case PROP_CONTAINER:
            g_value_set_int(value, self->container);
            break;
        case PROP_OUTPUT_FILE:
            g_value_set_string(value, self->output_file);
            break;
        case PROP_GPU_ID:
            g_value_set_uint(value, self->gpu_id);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static void rt_sink_finalize(GObject *obj)
{
    RtSink *self = (RtSink *)obj;
    g_free(self->output_file);
    G_OBJECT_CLASS(rt_sink_parent_class)->finalize(obj);
}

static GstFlowReturn rt_sink_render(GstBaseSink *sink, GstBuffer *buffer)
{
    (void)sink;
    (void)buffer;
    return GST_FLOW_OK;
}

static GstStaticPadTemplate sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void rt_sink_class_init(RtSinkClass *klass)
{
    GObjectClass *obj = G_OBJECT_CLASS(klass);
    GstElementClass *element = GST_ELEMENT_CLASS(klass);
    GstBaseSinkClass *base = GST_BASE_SINK_CLASS(klass);
    obj->set_property = rt_sink_set_property;
    obj->get_property = rt_sink_get_property;
    obj->finalize = rt_sink_finalize;
    g_object_class_install_property(obj, PROP_CONTAINER,
                                    g_param_spec_int("container", "Container",
                                                     "Ignored output container", 0, G_MAXINT, 0,
                                                     G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        obj, PROP_OUTPUT_FILE,
        g_param_spec_string("output-file", "Output file", "Ignored output path", NULL,
                            G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(obj, PROP_GPU_ID,
                                    g_param_spec_uint("gpu-id", "GPU ID", "Ignored GPU index", 0,
                                                      G_MAXUINT, 0,
                                                      G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    gst_element_class_add_static_pad_template(element, &sink_tmpl);
    gst_element_class_set_static_metadata(element, "Runtime source test sink", "Sink",
                                          "Consumes sample output with normal clock sync",
                                          "mainstream contributors");
    base->render = rt_sink_render;
}

static void rt_sink_init(RtSink *self)
{
    (void)self;
}

static gboolean plugin_init(GstPlugin *plugin)
{
    if (!mainstream_gst_test_stub_enabled())
        return TRUE;
    return gst_element_register(plugin, "nvvideoencfilesinkbin", GST_RANK_NONE, rt_sink_get_type());
}

GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, rtsourcesinkstandin,
                  "Test-only sink for unmodified runtime source sample", plugin_init, "1.0", "BSD",
                  "mainstream", "https://github.com/grimen/mainstream")
