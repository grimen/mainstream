/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Bare cpu-ci stand-in for GStreamer's "h264parse" (gst-plugins-bad), used
 * only by run_deepstream_test2_host.sh and only when the system factory is
 * missing (the wrapper puts this module on GST_PLUGIN_PATH in that case).
 *
 * Unmodified deepstream_test2_app.c links filesrc ! h264parse ! nvv4l2decoder.
 * filesrc emits no caps, and nvv4l2decoder picks its backend from the caps
 * event (no caps → its ghost pads stay untargeted → filesrc "not-linked").
 * Real h264parse fixes caps from the SPS; this stand-in announces
 * byte-stream/au H.264 with placeholder dimensions and forwards the bytes
 * untouched. It is not a parser: nvv4l2decoder's dummy backend turns each
 * forwarded buffer into one NV12 picture, which is all bare cpu-ci needs to
 * drive the app to EOS.
 *
 * Registers unconditionally (no "is h264parse already known?" guard): such a
 * guard also matches this plugin's own entry in a cached registry, so the
 * element would vanish on every load after the first scan.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include <gst/gst.h>

#define STANDIN_W 1920
#define STANDIN_H 1080

typedef struct _GstH264ParseStandin {
    GstElement parent;
    GstPad *sinkpad;
    GstPad *srcpad;
} GstH264ParseStandin;

typedef struct _GstH264ParseStandinClass {
    GstElementClass parent_class;
} GstH264ParseStandinClass;

#define GST_TYPE_H264PARSE_STANDIN (gst_h264parse_standin_get_type())
#define GST_H264PARSE_STANDIN(obj)                                                                 \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_H264PARSE_STANDIN, GstH264ParseStandin))
G_DEFINE_TYPE(GstH264ParseStandin, gst_h264parse_standin, GST_TYPE_ELEMENT);

static GstStaticPadTemplate sink_tmpl =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS, GST_STATIC_CAPS_ANY);

static GstStaticPadTemplate src_tmpl = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-h264, stream-format=(string)byte-stream, alignment=(string)au, "
                    "width=(int)[ 1, MAX ], height=(int)[ 1, MAX ]"));

static gboolean ensure_src_caps(GstH264ParseStandin *self)
{
    GstCaps *caps;
    gboolean ok;
    if (gst_pad_has_current_caps(self->srcpad))
        return TRUE;
    caps = gst_caps_new_simple("video/x-h264", "stream-format", G_TYPE_STRING, "byte-stream",
                               "alignment", G_TYPE_STRING, "au", "width", G_TYPE_INT, STANDIN_W,
                               "height", G_TYPE_INT, STANDIN_H, "framerate", GST_TYPE_FRACTION,
                               30, 1, NULL);
    ok = gst_pad_set_caps(self->srcpad, caps);
    gst_caps_unref(caps);
    return ok;
}

static gboolean standin_sink_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    GstH264ParseStandin *self = GST_H264PARSE_STANDIN(parent);
    switch (GST_EVENT_TYPE(event)) {
        case GST_EVENT_CAPS:
            /* Upstream caps (if any) are replaced by ours. */
            gst_event_unref(event);
            return ensure_src_caps(self);
        case GST_EVENT_SEGMENT:
            /* Sticky order: stream-start, caps, segment. */
            if (!ensure_src_caps(self)) {
                gst_event_unref(event);
                return FALSE;
            }
            break;
        default:
            break;
    }
    return gst_pad_event_default(pad, parent, event);
}

static GstFlowReturn standin_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    GstH264ParseStandin *self = GST_H264PARSE_STANDIN(parent);
    (void)pad;
    if (!ensure_src_caps(self)) {
        gst_buffer_unref(buf);
        return GST_FLOW_NOT_NEGOTIATED;
    }
    return gst_pad_push(self->srcpad, buf);
}

static void gst_h264parse_standin_class_init(GstH264ParseStandinClass *klass)
{
    GstElementClass *el = GST_ELEMENT_CLASS(klass);
    gst_element_class_set_static_metadata(el, "h264parse (test2 cpu-ci stand-in)",
                                          "Codec/Parser/Video",
                                          "Caps-announcing passthrough when gst-plugins-bad "
                                          "is absent",
                                          "mainstream contributors");
    gst_element_class_add_static_pad_template(el, &sink_tmpl);
    gst_element_class_add_static_pad_template(el, &src_tmpl);
}

static void gst_h264parse_standin_init(GstH264ParseStandin *self)
{
    self->sinkpad = gst_pad_new_from_static_template(&sink_tmpl, "sink");
    gst_pad_set_chain_function(self->sinkpad, GST_DEBUG_FUNCPTR(standin_chain));
    gst_pad_set_event_function(self->sinkpad, GST_DEBUG_FUNCPTR(standin_sink_event));
    GST_PAD_SET_PROXY_ALLOCATION(self->sinkpad);
    gst_element_add_pad(GST_ELEMENT(self), self->sinkpad);

    self->srcpad = gst_pad_new_from_static_template(&src_tmpl, "src");
    gst_pad_use_fixed_caps(self->srcpad);
    gst_element_add_pad(GST_ELEMENT(self), self->srcpad);
}

static gboolean plugin_init(GstPlugin *plugin)
{
    return gst_element_register(plugin, "h264parse", GST_RANK_MARGINAL,
                                GST_TYPE_H264PARSE_STANDIN);
}

#ifndef PACKAGE
#define PACKAGE "mainstream"
#endif
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, test2h264parsestandin,
                  "cpu-ci h264parse stand-in for unmodified deepstream-test2", plugin_init, "0.1",
                  "BSD", "mainstream", "https://github.com/grimen/mainstream")
