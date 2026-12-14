/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Contract: a VA factory is preferred by default only when its encoded sink
 * caps accept the stream. The fixture below never opens a VA device. */
#include <fcntl.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <unistd.h>

#include "gstnvv4l2dec.h"

static gboolean g_emit_dmabuf;
static gboolean g_emit_videometa;

typedef struct {
    GstElement parent;
    GstPad *src;
} TestVaDecoder;
typedef struct {
    GstElementClass parent_class;
} TestVaDecoderClass;
G_DEFINE_TYPE(TestVaDecoder, test_va_decoder, GST_TYPE_ELEMENT)

static GstStaticPadTemplate test_sink =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/x-h264, profile=(string)baseline"));
static GstStaticPadTemplate test_src = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS("video/x-raw, format=(string)NV12"));

static gboolean test_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    TestVaDecoder *self = (TestVaDecoder *)parent;
    (void)pad;
    if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS) {
        GstCaps *caps =
            gst_caps_from_string("video/x-raw,format=NV12,width=64,height=64,framerate=30/1");
        gst_event_unref(event);
        gboolean ok = gst_pad_push_event(self->src, gst_event_new_caps(caps));
        gst_caps_unref(caps);
        return ok;
    }
    return gst_pad_push_event(self->src, event);
}

static GstFlowReturn test_chain(GstPad *pad, GstObject *parent, GstBuffer *buffer)
{
    (void)pad;
    if (g_emit_dmabuf) {
        gsize sz = 64 * 64 * 3 / 2;
        char tmpl[] = "/tmp/nvv4l2dec-dmabuf-XXXXXX";
        int fd = mkstemp(tmpl);
        if (fd >= 0) {
            unlink(tmpl);
            if (ftruncate(fd, (off_t)sz) == 0) {
                GstAllocator *alloc = gst_dmabuf_allocator_new();
                GstMemory *mem = gst_dmabuf_allocator_alloc(alloc, fd, sz);
                GstBuffer *out = gst_buffer_new();
                gst_buffer_append_memory(out, mem);
                if (g_emit_videometa) {
                    gsize offsets[GST_VIDEO_MAX_PLANES] = {0, 64 * 64, 0, 0};
                    gint strides[GST_VIDEO_MAX_PLANES] = {64, 64, 0, 0};
                    gst_buffer_add_video_meta_full(out, GST_VIDEO_FRAME_FLAG_NONE,
                                                   GST_VIDEO_FORMAT_NV12, 64, 64, 2, offsets,
                                                   strides);
                }
                gst_object_unref(alloc);
                gst_buffer_unref(buffer);
                return gst_pad_push(((TestVaDecoder *)parent)->src, out);
            }
            close(fd);
        }
    }
    return gst_pad_push(((TestVaDecoder *)parent)->src, buffer);
}

static void test_va_decoder_class_init(TestVaDecoderClass *klass)
{
    GstElementClass *element = GST_ELEMENT_CLASS(klass);
    gst_element_class_set_static_metadata(element, "VA selection fixture", "Codec/Decoder/Video",
                                          "CPU-only VA selection fixture", "mainstream tests");
    gst_element_class_add_static_pad_template(element, &test_sink);
    gst_element_class_add_static_pad_template(element, &test_src);
}

static void test_va_decoder_init(TestVaDecoder *self)
{
    GstPad *sink = gst_pad_new_from_static_template(&test_sink, "sink");
    self->src = gst_pad_new_from_static_template(&test_src, "src");
    gst_pad_set_event_function(sink, test_event);
    gst_pad_set_chain_function(sink, test_chain);
    gst_element_add_pad(GST_ELEMENT(self), sink);
    gst_element_add_pad(GST_ELEMENT(self), self->src);
}

static gboolean run_case(const char *profile, gboolean hw_decode, gboolean expect_va)
{
    GError *error = NULL;
    gchar *description =
        g_strdup_printf("appsrc name=input format=time caps=video/x-h264,profile=%s,"
                        "stream-format=byte-stream,alignment=au,width=64,height=64,framerate=30/1 "
                        "! nvv4l2decoder name=wrapper %s ! fakesink sync=false",
                        profile, hw_decode ? "" : "hw-decode=false");
    GstElement *pipeline = gst_parse_launch(description, &error);
    g_free(description);
    if (!pipeline || error) {
        g_printerr("parse: %s\n", error ? error->message : "no pipeline");
        g_clear_error(&error);
        if (pipeline)
            gst_object_unref(pipeline);
        return FALSE;
    }
    GstElement *input = gst_bin_get_by_name(GST_BIN(pipeline), "input");
    GstElement *wrapper = gst_bin_get_by_name(GST_BIN(pipeline), "wrapper");
    GstBus *bus = gst_element_get_bus(pipeline);
    gboolean ok = gst_element_set_state(pipeline, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
    GstBuffer *buffer = gst_buffer_new_allocate(NULL, 4, NULL);
    gst_buffer_memset(buffer, 0, 0, 4);
    GstFlowReturn flow = GST_FLOW_ERROR;
    g_signal_emit_by_name(input, "push-buffer", buffer, &flow);
    gst_buffer_unref(buffer);
    ok &= flow == GST_FLOW_OK;
    g_signal_emit_by_name(input, "end-of-stream", &flow);
    ok &= flow == GST_FLOW_OK;
    GstMessage *message =
        gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    ok &= message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_EOS;
    GstElement *inner = gst_bin_get_by_name(GST_BIN(wrapper), "dec");
    GstElementFactory *factory = inner ? gst_element_get_factory(inner) : NULL;
    const char *name = factory ? gst_plugin_feature_get_name(GST_PLUGIN_FEATURE(factory)) : "";
    ok &= expect_va ? g_strcmp0(name, "vah264dec") == 0 : g_strcmp0(name, "vah264dec") != 0;
    if (!ok)
        g_printerr("profile=%s hw=%d inner=%s message=%s\n", profile, hw_decode, name,
                   message ? GST_MESSAGE_TYPE_NAME(message) : "none");
    if (inner)
        gst_object_unref(inner);
    if (message)
        gst_message_unref(message);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(bus);
    gst_object_unref(input);
    gst_object_unref(wrapper);
    gst_object_unref(pipeline);
    return ok;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    GstElementFactory *real = gst_element_factory_find("vah264dec");
    if (real) {
        gst_registry_remove_feature(gst_registry_get(), GST_PLUGIN_FEATURE(real));
        gst_object_unref(real);
    }
    if (!gst_element_register(NULL, "vah264dec", GST_RANK_PRIMARY + 10,
                              test_va_decoder_get_type()) ||
        !gst_nv_v4l2_dec_register(NULL))
        return 1;
    gboolean ok = run_case("baseline", TRUE, TRUE);
    ok &= run_case("high", TRUE, FALSE);
    ok &= run_case("baseline", FALSE, FALSE);
    g_emit_dmabuf = TRUE;
    g_emit_videometa = TRUE;
    ok &= run_case("baseline", TRUE, TRUE);
    g_emit_videometa = FALSE;
    ok &= run_case("baseline", TRUE, TRUE);
    g_emit_dmabuf = FALSE;
    return ok ? 0 : 1;
}
