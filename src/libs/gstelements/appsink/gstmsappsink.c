/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * GstAppSink emits "eos" when the stream ends and "new-sample" only when a
 * buffer is queued. The stock appsrc callback prints EOS from inside
 * new-sample, after gst_app_sink_pull_sample, and does not connect "eos".
 * This subclass is registered as appsink at a higher rank. After the parent
 * has recorded EOS and drained the queue, it emits new-sample once so that
 * callback observes gst_app_sink_is_eos.
 */
#include <gst/app/gstappsink.h>
#include <gst/gst.h>

typedef struct _GstMsAppSink {
    GstAppSink parent;
} GstMsAppSink;

typedef struct _GstMsAppSinkClass {
    GstAppSinkClass parent_class;
} GstMsAppSinkClass;

G_DEFINE_TYPE(GstMsAppSink, gst_ms_app_sink, GST_TYPE_APP_SINK)

static gboolean gst_ms_app_sink_event(GstBaseSink *sink, GstEvent *event)
{
    GstEventType type = GST_EVENT_TYPE(event);
    GstBaseSinkClass *parent_class = GST_BASE_SINK_CLASS(gst_ms_app_sink_parent_class);
    gboolean ok = parent_class->event(sink, event);
    gboolean emit = FALSE;
    GstFlowReturn flow = GST_FLOW_OK;

    if (!ok || type != GST_EVENT_EOS || !gst_app_sink_is_eos(GST_APP_SINK(sink)))
        return ok;
    g_object_get(sink, "emit-signals", &emit, NULL);
    if (emit)
        g_signal_emit_by_name(sink, "new-sample", &flow);
    return ok;
}

static void gst_ms_app_sink_class_init(GstMsAppSinkClass *klass)
{
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstBaseSinkClass *base_class = GST_BASE_SINK_CLASS(klass);

    gst_element_class_set_static_metadata(element_class, "AppSink", "Generic/Sink",
                                          "Application sink that reports EOS through new-sample",
                                          "mainstream contributors");
    base_class->event = gst_ms_app_sink_event;
}

static void gst_ms_app_sink_init(GstMsAppSink *sink)
{
    (void)sink;
}

gboolean gst_ms_app_sink_register(GstPlugin *plugin)
{
    return gst_element_register(plugin, "appsink", GST_RANK_PRIMARY, gst_ms_app_sink_get_type());
}
