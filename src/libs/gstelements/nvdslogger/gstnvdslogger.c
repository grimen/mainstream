/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdslogger — identity transform that counts frames and, when show-fps is
 * set, prints the measured FPS once per fps-measurement-interval-sec.
 * Buffers are passed through. This is the element the samples request;
 * it is not the test3 harness stand-in.
 */
#include "gstnvdslogger.h"

#include <gst/base/gstbasetransform.h>

typedef struct {
    GstBaseTransform parent;
    guint interval_sec;
    gboolean show_fps;
    guint frames;
    guint window_frames;
    gint64 window_start_us;
} GstNvDsLogger;

typedef struct {
    GstBaseTransformClass parent_class;
} GstNvDsLoggerClass;

G_DEFINE_TYPE(GstNvDsLogger, gst_nvds_logger, GST_TYPE_BASE_TRANSFORM);

enum { PROP_0, PROP_INTERVAL, PROP_SHOW_FPS };

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);
static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static void gst_nvds_logger_set_property(GObject *obj, guint id, const GValue *value,
                                         GParamSpec *pspec)
{
    GstNvDsLogger *self = (GstNvDsLogger *)obj;
    switch (id) {
        case PROP_INTERVAL:
            self->interval_sec = g_value_get_uint(value);
            break;
        case PROP_SHOW_FPS:
            self->show_fps = g_value_get_boolean(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static void gst_nvds_logger_get_property(GObject *obj, guint id, GValue *value, GParamSpec *pspec)
{
    GstNvDsLogger *self = (GstNvDsLogger *)obj;
    switch (id) {
        case PROP_INTERVAL:
            g_value_set_uint(value, self->interval_sec);
            break;
        case PROP_SHOW_FPS:
            g_value_set_boolean(value, self->show_fps);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(obj, id, pspec);
    }
}

static GstCaps *gst_nvds_logger_transform_caps(GstBaseTransform *base, GstPadDirection direction,
                                               GstCaps *caps, GstCaps *filter)
{
    GstCaps *out = gst_caps_ref(caps);
    (void)base;
    (void)direction;
    if (filter) {
        GstCaps *hit = gst_caps_intersect_full(filter, out, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(out);
        out = hit;
    }
    return out;
}

static GstFlowReturn gst_nvds_logger_transform_ip(GstBaseTransform *base, GstBuffer *buf)
{
    GstNvDsLogger *self = (GstNvDsLogger *)base;
    gint64 now;
    (void)buf;
    self->frames++;
    self->window_frames++;
    if (!self->show_fps || self->interval_sec == 0)
        return GST_FLOW_OK;
    now = g_get_monotonic_time();
    if (self->window_start_us == 0)
        self->window_start_us = now;
    if (now - self->window_start_us >= (gint64)self->interval_sec * G_USEC_PER_SEC) {
        gdouble seconds = (gdouble)(now - self->window_start_us) / (gdouble)G_USEC_PER_SEC;
        g_print("nvdslogger: fps=%.2f frames=%u\n",
                seconds > 0.0 ? (gdouble)self->window_frames / seconds : 0.0, self->frames);
        self->window_frames = 0;
        self->window_start_us = now;
    }
    return GST_FLOW_OK;
}

static gboolean gst_nvds_logger_sink_event(GstBaseTransform *base, GstEvent *event)
{
    GstNvDsLogger *self = (GstNvDsLogger *)base;
    if (GST_EVENT_TYPE(event) == GST_EVENT_EOS && self->show_fps)
        g_print("nvdslogger: eos frames=%u\n", self->frames);
    return GST_BASE_TRANSFORM_CLASS(gst_nvds_logger_parent_class)->sink_event(base, event);
}

static void gst_nvds_logger_class_init(GstNvDsLoggerClass *klass)
{
    GObjectClass *object_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *transform_class = GST_BASE_TRANSFORM_CLASS(klass);

    object_class->set_property = gst_nvds_logger_set_property;
    object_class->get_property = gst_nvds_logger_get_property;
    g_object_class_install_property(
        object_class, PROP_INTERVAL,
        g_param_spec_uint("fps-measurement-interval-sec", "FPS measurement interval",
                          "Seconds between FPS reports", 1, G_MAXUINT, 5,
                          G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    g_object_class_install_property(
        object_class, PROP_SHOW_FPS,
        g_param_spec_boolean("show-fps", "Show FPS", "Print the measured frame rate", FALSE,
                             G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS));
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_template);
    gst_element_class_set_static_metadata(element_class, "NvDsLogger", "Filter",
                                          "Count frames and print FPS", "mainstream contributors");
    transform_class->transform_caps = GST_DEBUG_FUNCPTR(gst_nvds_logger_transform_caps);
    transform_class->transform_ip = GST_DEBUG_FUNCPTR(gst_nvds_logger_transform_ip);
    transform_class->sink_event = GST_DEBUG_FUNCPTR(gst_nvds_logger_sink_event);
    /* passthrough would skip transform_ip, so the frame count would stay 0. */
    transform_class->passthrough_on_same_caps = FALSE;
}

static void gst_nvds_logger_init(GstNvDsLogger *self)
{
    self->interval_sec = 5;
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
}

gboolean gst_nvds_logger_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvdslogger", GST_RANK_PRIMARY, gst_nvds_logger_get_type());
}
