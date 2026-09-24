/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Stand-in "nvdslogger" for run_deepstream_test3_host.sh only (#282). The
 * runtime has no nvdslogger element yet, and unmodified deepstream-test3
 * exits ("One element could not be created") without it. The wrapper puts
 * this module on GST_PLUGIN_PATH only when no real nvdslogger factory is
 * found, like test2's h264parse stand-in.
 *
 * A passthrough with the two properties the DS apps set
 * (fps-measurement-interval-sec, show-fps); it measures nothing. It is not
 * the element: a real one belongs in src/libs/gstelements.
 */
#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>

#ifndef PACKAGE
#define PACKAGE "mainstream-test3-standin"
#endif

typedef struct _GstNvDsLoggerStandin {
    GstBaseTransform parent;
    guint interval_sec;
    gboolean show_fps;
} GstNvDsLoggerStandin;

typedef struct _GstNvDsLoggerStandinClass {
    GstBaseTransformClass parent_class;
} GstNvDsLoggerStandinClass;

G_DEFINE_TYPE(GstNvDsLoggerStandin, gst_nvdslogger_standin, GST_TYPE_BASE_TRANSFORM);

enum { PROP_0, PROP_INTERVAL, PROP_SHOW_FPS };

static GstStaticPadTemplate sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
static GstStaticPadTemplate src_tmpl =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void standin_set_property(GObject *obj, guint id, const GValue *v, GParamSpec *ps)
{
    GstNvDsLoggerStandin *self = (GstNvDsLoggerStandin *)obj;
    switch (id) {
        case PROP_INTERVAL:
            self->interval_sec = g_value_get_uint(v);
            break;
        case PROP_SHOW_FPS:
            self->show_fps = g_value_get_boolean(v);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, ps);
    }
}

static void standin_get_property(GObject *obj, guint id, GValue *v, GParamSpec *ps)
{
    GstNvDsLoggerStandin *self = (GstNvDsLoggerStandin *)obj;
    switch (id) {
        case PROP_INTERVAL:
            g_value_set_uint(v, self->interval_sec);
            break;
        case PROP_SHOW_FPS:
            g_value_set_boolean(v, self->show_fps);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, ps);
    }
}

static GstFlowReturn standin_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    (void)trans;
    (void)buf;
    return GST_FLOW_OK;
}

static void gst_nvdslogger_standin_class_init(GstNvDsLoggerStandinClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *bt_class = GST_BASE_TRANSFORM_CLASS(klass);

    gobject_class->set_property = standin_set_property;
    gobject_class->get_property = standin_get_property;
    g_object_class_install_property(
        gobject_class, PROP_INTERVAL,
        g_param_spec_uint("fps-measurement-interval-sec", "FPS measurement interval",
                          "Seconds between FPS reports (stand-in: stored only)", 1, G_MAXUINT, 1,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        gobject_class, PROP_SHOW_FPS,
        g_param_spec_boolean("show-fps", "Show FPS", "Print FPS (stand-in: stored only)", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    gst_element_class_add_static_pad_template(element_class, &sink_tmpl);
    gst_element_class_add_static_pad_template(element_class, &src_tmpl);
    gst_element_class_set_static_metadata(element_class, "nvdslogger stand-in (test3 harness)",
                                          "Generic", "Passthrough; test harness only",
                                          "mainstream contributors");
    bt_class->transform_ip = standin_transform_ip;
    bt_class->passthrough_on_same_caps = TRUE;
}

static void gst_nvdslogger_standin_init(GstNvDsLoggerStandin *self)
{
    self->interval_sec = 1;
}

static gboolean plugin_init(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvdslogger", GST_RANK_NONE,
                                gst_nvdslogger_standin_get_type());
}

GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, test3nvdsloggerstandin,
                  "nvdslogger stand-in for the deepstream-test3 harness", plugin_init, "1.0", "BSD",
                  "mainstream", "https://github.com/grimen/mainstream")
