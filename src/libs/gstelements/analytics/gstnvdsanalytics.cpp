/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Slim nvdsanalytics element: identity video transform + unique-id.
 * Core ROI/line/overcrowd lives in libnvds_analytics (GREEN port).
 */
#include "gstnvdsanalytics.h"

#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <string.h>

#include "nvds_analytics.h"

typedef struct _GstNvDsAnalytics {
    GstBaseTransform parent;
    guint unique_id;
    gboolean enable;
} GstNvDsAnalytics;

typedef struct _GstNvDsAnalyticsClass {
    GstBaseTransformClass parent_class;
} GstNvDsAnalyticsClass;

enum { PROP_0, PROP_UNIQUE_ID, PROP_ENABLE };

G_DEFINE_TYPE(GstNvDsAnalytics, gst_nvdsanalytics, GST_TYPE_BASE_TRANSFORM)

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-raw, format=(string){ RGBA, NV12 }"));
static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-raw, format=(string){ RGBA, NV12 }"));

static void gst_nvdsanalytics_set_property(GObject *object, guint prop_id, const GValue *value,
                                           GParamSpec *pspec)
{
    GstNvDsAnalytics *self = (GstNvDsAnalytics *)object;
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            self->unique_id = g_value_get_uint(value);
            break;
        case PROP_ENABLE:
            self->enable = g_value_get_boolean(value);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
    }
}

static void gst_nvdsanalytics_get_property(GObject *object, guint prop_id, GValue *value,
                                           GParamSpec *pspec)
{
    GstNvDsAnalytics *self = (GstNvDsAnalytics *)object;
    switch (prop_id) {
        case PROP_UNIQUE_ID:
            g_value_set_uint(value, self->unique_id);
            break;
        case PROP_ENABLE:
            g_value_set_boolean(value, self->enable);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
    }
}

static GstFlowReturn gst_nvdsanalytics_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvDsAnalytics *self = (GstNvDsAnalytics *)trans;
    (void)buf;
    if (!self->enable)
        return GST_FLOW_OK;
    return GST_FLOW_OK;
}

static void gst_nvdsanalytics_class_init(GstNvDsAnalyticsClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS(klass);
    gobject_class->set_property = gst_nvdsanalytics_set_property;
    gobject_class->get_property = gst_nvdsanalytics_get_property;
    g_object_class_install_property(
        gobject_class, PROP_UNIQUE_ID,
        g_param_spec_uint("unique-id", "Unique ID", "nvdsanalytics instance id", 0, G_MAXUINT, 17,
                          (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_ENABLE,
        g_param_spec_boolean("enable", "Enable", "Enable analytics", TRUE,
                             (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    gst_element_class_set_static_metadata(element_class, "NvDsAnalytics", "Filter/Video",
                                          "ROI / line-crossing / overcrowding (CPU)", "mainstream");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_template);
    trans_class->transform_ip = GST_DEBUG_FUNCPTR(gst_nvdsanalytics_transform_ip);
    trans_class->passthrough_on_same_caps = TRUE;
}

static void gst_nvdsanalytics_init(GstNvDsAnalytics *self)
{
    self->unique_id = 17;
    self->enable = TRUE;
}

gboolean gst_nvdsanalytics_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "nvdsanalytics", GST_RANK_PRIMARY,
                                gst_nvdsanalytics_get_type());
}
