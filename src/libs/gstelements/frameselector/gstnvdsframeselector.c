/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsframeselector — identity GstBaseTransform that keeps every Nth buffer.
 * CLOSED-SET name (libnvdsgst_frameselector); clean-room. interval=1 is
 * passthrough; interval=N forwards buffers whose 0-based index % N == 0.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdsframeselector.h"

#include <gst/base/gstbasetransform.h>

GST_DEBUG_CATEGORY_STATIC(gst_nvdsframeselector_debug);
#define GST_CAT_DEFAULT gst_nvdsframeselector_debug

#define DEFAULT_INTERVAL 1
#define VIDEO_CAPS                                                                                 \
    "video/x-raw, format=(string){ RGBA, NV12, I420, RGB, BGR, BGRx }; "                           \
    "video/x-raw(memory:NVMM), format=(string){ RGBA, NV12, I420 }"

enum { PROP_0, PROP_INTERVAL };

typedef struct _GstNvDsFrameSelector {
    GstBaseTransform parent;
    guint interval;
    guint64 count;
} GstNvDsFrameSelector;

typedef struct _GstNvDsFrameSelectorClass {
    GstBaseTransformClass parent_class;
} GstNvDsFrameSelectorClass;

#define GST_TYPE_NVDSFRAMESELECTOR (gst_nvdsframeselector_get_type())
#define GST_NVDSFRAMESELECTOR(obj)                                                                 \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NVDSFRAMESELECTOR, GstNvDsFrameSelector))

G_DEFINE_TYPE(GstNvDsFrameSelector, gst_nvdsframeselector, GST_TYPE_BASE_TRANSFORM)

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS(VIDEO_CAPS));
static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(VIDEO_CAPS));

static void gst_nvdsframeselector_set_property(GObject *object, guint prop_id, const GValue *value,
                                               GParamSpec *pspec)
{
    GstNvDsFrameSelector *self = GST_NVDSFRAMESELECTOR(object);
    switch (prop_id) {
        case PROP_INTERVAL:
            GST_OBJECT_LOCK(self);
            self->interval = g_value_get_uint(value);
            GST_OBJECT_UNLOCK(self);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_nvdsframeselector_get_property(GObject *object, guint prop_id, GValue *value,
                                               GParamSpec *pspec)
{
    GstNvDsFrameSelector *self = GST_NVDSFRAMESELECTOR(object);
    switch (prop_id) {
        case PROP_INTERVAL:
            GST_OBJECT_LOCK(self);
            g_value_set_uint(value, self->interval);
            GST_OBJECT_UNLOCK(self);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static gboolean gst_nvdsframeselector_start(GstBaseTransform *trans)
{
    GstNvDsFrameSelector *self = GST_NVDSFRAMESELECTOR(trans);
    self->count = 0;
    return TRUE;
}

static gboolean gst_nvdsframeselector_sink_event(GstBaseTransform *trans, GstEvent *event)
{
    GstNvDsFrameSelector *self = GST_NVDSFRAMESELECTOR(trans);
    if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_STOP)
        self->count = 0;
    return GST_BASE_TRANSFORM_CLASS(gst_nvdsframeselector_parent_class)->sink_event(trans, event);
}

static GstFlowReturn gst_nvdsframeselector_transform_ip(GstBaseTransform *trans, GstBuffer *buf)
{
    GstNvDsFrameSelector *self = GST_NVDSFRAMESELECTOR(trans);
    guint n;
    gboolean keep;
    (void)buf;
    GST_OBJECT_LOCK(self);
    n = self->interval;
    if (n == 0)
        n = 1;
    keep = (self->count % n) == 0;
    self->count++;
    GST_OBJECT_UNLOCK(self);
    if (!keep)
        return GST_BASE_TRANSFORM_FLOW_DROPPED;
    return GST_FLOW_OK;
}

static void gst_nvdsframeselector_class_init(GstNvDsFrameSelectorClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseTransformClass *trans_class = GST_BASE_TRANSFORM_CLASS(klass);

    gobject_class->set_property = gst_nvdsframeselector_set_property;
    gobject_class->get_property = gst_nvdsframeselector_get_property;

    g_object_class_install_property(
        gobject_class, PROP_INTERVAL,
        g_param_spec_uint("interval", "Interval",
                          "Keep every Nth buffer (1 = identity; 0 treated as 1)", 0, G_MAXUINT,
                          DEFAULT_INTERVAL,
                          (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));

    gst_element_class_set_static_metadata(element_class, "nvdsframeselector", "Filter/Video",
                                          "Keep every Nth buffer (identity + interval)",
                                          "mainstream");
    gst_element_class_add_static_pad_template(element_class, &sink_template);
    gst_element_class_add_static_pad_template(element_class, &src_template);

    trans_class->start = GST_DEBUG_FUNCPTR(gst_nvdsframeselector_start);
    trans_class->sink_event = GST_DEBUG_FUNCPTR(gst_nvdsframeselector_sink_event);
    trans_class->transform_ip = GST_DEBUG_FUNCPTR(gst_nvdsframeselector_transform_ip);
    trans_class->passthrough_on_same_caps = FALSE;
}

static void gst_nvdsframeselector_init(GstNvDsFrameSelector *self)
{
    self->interval = DEFAULT_INTERVAL;
    self->count = 0;
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), TRUE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

gboolean gst_nvdsframeselector_register(GstPlugin *plugin)
{
    GST_DEBUG_CATEGORY_INIT(gst_nvdsframeselector_debug, "nvdsframeselector", 0,
                            "nvdsframeselector");
    return gst_element_register(plugin, "nvdsframeselector", GST_RANK_PRIMARY,
                                GST_TYPE_NVDSFRAMESELECTOR);
}
