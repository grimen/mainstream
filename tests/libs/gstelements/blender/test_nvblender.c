/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvblender (packet #186).
 *
 * Derived from PARITY §5 (HIP blend / compositor stand-in for CLOSED-SET
 * nvblender), NvBufSurfTransformCompositeBlend docs (src0/src1 alpha mix),
 * and the packet gate: two RGBA inputs → blended output; probe mixed pixels.
 * There is no public gst-nvblender property table in DS 9.1 docs; gpu-id is
 * the universal DS device property. Unknown names are no-ops.
 *
 * Host path always runs. Dummy host zeros + device fill belong in the GPU
 * extra (SKIP without HIP).
 */
#include <stdio.h>
#include <string.h>

#include <gst/gst.h>
#include <gst/video/video.h>

#include "gstnvblender.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstElement *make_blender(void)
{
    GstElement *e = gst_element_factory_make("nvblender", NULL);
    CHECK(e != NULL, "factory nvblender");
    return e;
}

static void test_factory(void)
{
    GstElement *e = make_blender();
    GstPad *p;
    GstElementFactory *f;
    if (!e)
        return;
    CHECK(g_strcmp0(G_OBJECT_TYPE_NAME(e), "GstNvBlender") == 0, "GType name");
    f = gst_element_get_factory(e);
    CHECK(f && gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(f)) == GST_RANK_PRIMARY,
          "rank PRIMARY");
    p = gst_element_get_static_pad(e, "sink_0");
    CHECK(p != NULL, "pad sink_0");
    if (p)
        gst_object_unref(p);
    p = gst_element_get_static_pad(e, "sink_1");
    CHECK(p != NULL, "pad sink_1");
    if (p)
        gst_object_unref(p);
    p = gst_element_get_static_pad(e, "src");
    CHECK(p != NULL, "pad src");
    if (p)
        gst_object_unref(p);
    gst_object_unref(e);
}

static void test_properties_exist(void)
{
    GstElement *e = make_blender();
    static const char *names[] = {"gpu-id", "alpha", "nvbuf-memory-type"};
    int i;
    if (!e)
        return;
    for (i = 0; i < (int)G_N_ELEMENTS(names); i++) {
        GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), names[i]);
        CHECK(ps != NULL, names[i]);
    }
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_blender();
    guint gpu = 99;
    gfloat alpha = -1.0f;
    gint mem = -1;
    if (!e)
        return;
    g_object_get(e, "gpu-id", &gpu, "alpha", &alpha, "nvbuf-memory-type", &mem, NULL);
    CHECK(gpu == 0, "gpu-id default 0");
    CHECK(alpha > 0.49f && alpha < 0.51f, "alpha default 0.5 (equal mix)");
    CHECK(mem == 0, "nvbuf-memory-type default 0");
    g_object_set(e, "gpu-id", 2u, "alpha", 0.25f, "nvbuf-memory-type", 2, NULL);
    gpu = 0;
    alpha = 0.0f;
    mem = 0;
    g_object_get(e, "gpu-id", &gpu, "alpha", &alpha, "nvbuf-memory-type", &mem, NULL);
    CHECK(gpu == 2, "gpu-id roundtrip");
    CHECK(alpha > 0.24f && alpha < 0.26f, "alpha roundtrip");
    CHECK(mem == 2, "nvbuf-memory-type roundtrip");
    gst_object_unref(e);
}

typedef struct {
    GAsyncQueue *q;
} RecvCtx;

static GstFlowReturn recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    RecvCtx *ctx = gst_pad_get_element_private(pad);
    (void)parent;
    g_async_queue_push(ctx->q, buf);
    return GST_FLOW_OK;
}

static gboolean recv_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    (void)pad;
    (void)parent;
    gst_event_unref(event);
    return TRUE;
}

static GstPad *make_recv_pad(RecvCtx *ctx)
{
    GstPad *pad = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(pad, ctx);
    gst_pad_set_chain_function(pad, recv_chain);
    gst_pad_set_event_function(pad, recv_event);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static GstPad *make_push_pad(const char *name)
{
    GstPad *pad = gst_pad_new(name, GST_PAD_SRC);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static GstCaps *rgba_caps(gint w, gint h)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA", "width", G_TYPE_INT,
                               w, "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
}

static gboolean push_preamble(GstPad *src, GstCaps *caps, const char *sid)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(src, gst_event_new_stream_start(sid)))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static GstBuffer *make_rgba(gint w, gint h, guint8 r, guint8 g, guint8 b, guint8 a)
{
    GstVideoInfo info;
    GstVideoFrame f;
    GstBuffer *buf;
    gint x, y;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!buf)
        return NULL;
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        gst_buffer_unref(buf);
        return NULL;
    }
    for (y = 0; y < h; y++) {
        guint8 *row =
            (guint8 *)GST_VIDEO_FRAME_PLANE_DATA(&f, 0) + y * GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        for (x = 0; x < w; x++) {
            row[x * 4 + 0] = r;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = b;
            row[x * 4 + 3] = a;
        }
    }
    gst_video_frame_unmap(&f);
    gst_buffer_add_video_meta(buf, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_RGBA, w, h);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static guint8 px_at(GstBuffer *buf, gint w, gint h, gint x, gint y, gint c)
{
    GstVideoInfo info;
    GstVideoFrame f;
    guint8 v = 0;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, w, h);
    if (!gst_video_frame_map(&f, &info, buf, GST_MAP_READ))
        return 0;
    {
        guint8 *p = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        if (p && x >= 0 && y >= 0 && x < w && y < h)
            v = p[y * stride + x * 4 + c];
    }
    gst_video_frame_unmap(&f);
    return v;
}

static GstBuffer *run_red_blue(void)
{
    GstElement *b = make_blender();
    GstBuffer *out = NULL;
    GstPad *sink0, *sink1, *src;
    GstPad *push0, *push1, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    if (!b)
        return NULL;
    sink0 = gst_element_get_static_pad(b, "sink_0");
    sink1 = gst_element_get_static_pad(b, "sink_1");
    src = gst_element_get_static_pad(b, "src");
    ctx.q = g_async_queue_new();
    push0 = make_push_pad("src0");
    push1 = make_push_pad("src1");
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push0, sink0) == GST_PAD_LINK_OK, "link sink_0");
    CHECK(gst_pad_link(push1, sink1) == GST_PAD_LINK_OK, "link sink_1");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(b, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    caps = rgba_caps(32, 32);
    CHECK(push_preamble(push0, caps, "bl-0"), "preamble 0");
    CHECK(push_preamble(push1, caps, "bl-1"), "preamble 1");
    {
        GstBuffer *red = make_rgba(32, 32, 255, 0, 0, 255);
        GstBuffer *blue = make_rgba(32, 32, 0, 0, 255, 255);
        CHECK(red && blue, "alloc red/blue");
        if (red)
            CHECK(gst_pad_push(push0, red) == GST_FLOW_OK, "push red");
        if (blue)
            CHECK(gst_pad_push(push1, blue) == GST_FLOW_OK, "push blue");
    }
    out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
    CHECK(out != NULL, "nvblender emitted blended frame");
    gst_element_set_state(b, GST_STATE_NULL);
    gst_pad_set_active(push0, FALSE);
    gst_pad_set_active(push1, FALSE);
    gst_pad_set_active(recv, FALSE);
    gst_object_unref(push0);
    gst_object_unref(push1);
    gst_object_unref(recv);
    gst_object_unref(sink0);
    gst_object_unref(sink1);
    gst_object_unref(src);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_object_unref(b);
    return out;
}

static void test_mixed_pixels_host(void)
{
    GstBuffer *out = run_red_blue();
    guint8 r, g, b;
    if (!out)
        return;
    r = px_at(out, 32, 32, 4, 4, 0);
    g = px_at(out, 32, 32, 4, 4, 1);
    b = px_at(out, 32, 32, 4, 4, 2);
    /* Equal mix of opaque red and blue: both R and B channels present, not a
     * pure copy of either input. */
    CHECK(r > 32 && r < 224, "blended red channel mixed");
    CHECK(b > 32 && b < 224, "blended blue channel mixed");
    CHECK(g < 32, "green stays near zero");
    gst_buffer_unref(out);
}

typedef struct {
    int mixed;
    int seen;
} MixProbe;

static GstPadProbeReturn mix_probe(GstPad *pad, GstPadProbeInfo *info, gpointer user)
{
    MixProbe *m = user;
    GstBuffer *buf;
    (void)pad;
    if (!(GST_PAD_PROBE_INFO_TYPE(info) & GST_PAD_PROBE_TYPE_BUFFER))
        return GST_PAD_PROBE_OK;
    buf = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buf)
        return GST_PAD_PROBE_OK;
    m->seen++;
    {
        guint8 r = px_at(buf, 32, 32, 8, 8, 0);
        guint8 b = px_at(buf, 32, 32, 8, 8, 2);
        if (r > 32 && r < 224 && b > 32 && b < 224)
            m->mixed++;
    }
    return GST_PAD_PROBE_OK;
}

static void test_pipeline_mixed(void)
{
    GError *err = NULL;
    MixProbe probe = {0, 0};
    GstElement *pipe = gst_parse_launch(
        "videotestsrc pattern=red num-buffers=4 ! "
        "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1 ! queue ! b.sink_0 "
        "videotestsrc pattern=blue num-buffers=4 ! "
        "video/x-raw,format=RGBA,width=32,height=32,framerate=30/1 ! queue ! b.sink_1 "
        "nvblender name=b ! fakesink sync=false",
        &err);
    GstElement *b;
    GstPad *src;
    GstBus *bus;
    GstMessage *msg;
    CHECK(pipe != NULL, "parse nvblender pipeline");
    if (!pipe) {
        fprintf(stderr, "parse: %s\n", err ? err->message : "?");
        g_clear_error(&err);
        return;
    }
    b = gst_bin_get_by_name(GST_BIN(pipe), "b");
    CHECK(b != NULL, "named nvblender");
    src = b ? gst_element_get_static_pad(b, "src") : NULL;
    CHECK(src != NULL, "blender src pad");
    if (src)
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, mix_probe, &probe, NULL);
    bus = gst_element_get_bus(pipe);
    CHECK(gst_element_set_state(pipe, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "pipeline PLAYING");
    msg = gst_bus_timed_pop_filtered(bus, 10 * GST_SECOND, GST_MESSAGE_ERROR | GST_MESSAGE_EOS);
    CHECK(msg != NULL, "pipeline EOS or error");
    if (msg) {
        CHECK(GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS, "pipeline EOS");
        gst_message_unref(msg);
    }
    CHECK(probe.seen > 0, "pipeline produced buffers");
    CHECK(probe.mixed > 0, "pipeline mixed pixels");
    gst_element_set_state(pipe, GST_STATE_NULL);
    if (src)
        gst_object_unref(src);
    if (b)
        gst_object_unref(b);
    gst_object_unref(bus);
    gst_object_unref(pipe);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvblender_register(NULL), "register nvblender");
    test_factory();
    test_properties_exist();
    test_property_defaults();
    test_mixed_pixels_host();
    test_pipeline_mixed();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvblender: all checks passed\n");
    return 0;
}
