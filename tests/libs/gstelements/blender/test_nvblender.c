/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvblender.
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
    guint segments;
    guint caps_count;
    guint stream_starts;
    guint flush_starts;
    guint flush_stops;
    gint width;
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
    RecvCtx *ctx = gst_pad_get_element_private(pad);
    (void)parent;
    if (GST_EVENT_TYPE(event) == GST_EVENT_SEGMENT)
        ctx->segments++;
    if (GST_EVENT_TYPE(event) == GST_EVENT_STREAM_START)
        ctx->stream_starts++;
    if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_START)
        ctx->flush_starts++;
    if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_STOP)
        ctx->flush_stops++;
    if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS) {
        GstCaps *caps = NULL;
        GstVideoInfo info;
        gst_event_parse_caps(event, &caps);
        if (caps && gst_video_info_from_caps(&info, caps)) {
            ctx->caps_count++;
            ctx->width = GST_VIDEO_INFO_WIDTH(&info);
        }
    }
    gst_event_unref(event);
    return TRUE;
}

static gboolean recv_query(GstPad *pad, GstObject *parent, GstQuery *query)
{
    (void)pad;
    (void)parent;
    if (GST_QUERY_TYPE(query) == GST_QUERY_ACCEPT_CAPS) {
        gst_query_set_accept_caps_result(query, TRUE);
        return TRUE;
    }
    if (GST_QUERY_TYPE(query) == GST_QUERY_CAPS) {
        GstCaps *caps = gst_caps_new_any();
        gst_query_set_caps_result(query, caps);
        gst_caps_unref(caps);
        return TRUE;
    }
    return FALSE;
}

static GstPad *make_recv_pad(RecvCtx *ctx)
{
    GstPad *pad = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(pad, ctx);
    gst_pad_set_chain_function(pad, recv_chain);
    gst_pad_set_event_function(pad, recv_event);
    gst_pad_set_query_function(pad, recv_query);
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

static GstBuffer *run_red_blue(gfloat alpha)
{
    GstElement *b = make_blender();
    GstBuffer *out = NULL;
    GstPad *sink0, *sink1, *src;
    GstPad *push0, *push1, *recv;
    RecvCtx ctx = {0};
    GstCaps *caps;
    if (!b)
        return NULL;
    g_object_set(b, "alpha", alpha, NULL);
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

/* Two timestamped input streams must preserve frame order when one upstream
 * branch runs ahead. Pairing the newest frame from one branch with the oldest
 * frame from the other loses a frame and changes its presentation timestamp. */
static void test_ordered_pairs(void)
{
    GstElement *b = make_blender();
    GstPad *sink0, *sink1, *src, *push0, *push1, *recv;
    GstCaps *caps;
    GstBuffer *a0, *a1, *b0, *b1, *out;
    RecvCtx ctx = {0};
    if (!b)
        return;
    sink0 = gst_element_get_static_pad(b, "sink_0");
    sink1 = gst_element_get_static_pad(b, "sink_1");
    src = gst_element_get_static_pad(b, "src");
    push0 = make_push_pad("ahead");
    push1 = make_push_pad("behind");
    ctx.q = g_async_queue_new();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push0, sink0) == GST_PAD_LINK_OK, "ordered link 0");
    CHECK(gst_pad_link(push1, sink1) == GST_PAD_LINK_OK, "ordered link 1");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "ordered link src");
    CHECK(gst_element_set_state(b, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "ordered PLAYING");
    caps = rgba_caps(8, 8);
    CHECK(push_preamble(push0, caps, "ordered-0"), "ordered preamble 0");
    CHECK(push_preamble(push1, caps, "ordered-1"), "ordered preamble 1");
    a0 = make_rgba(8, 8, 255, 0, 0, 255);
    a1 = make_rgba(8, 8, 0, 255, 0, 255);
    b0 = make_rgba(8, 8, 0, 0, 255, 255);
    b1 = make_rgba(8, 8, 255, 255, 255, 255);
    CHECK(a0 && a1 && b0 && b1, "ordered buffers allocated");
    if (a0 && a1 && b0 && b1) {
        GST_BUFFER_PTS(a1) = GST_SECOND / 30;
        GST_BUFFER_PTS(b1) = GST_SECOND / 30;
        CHECK(gst_pad_push(push0, a0) == GST_FLOW_OK, "ordered push a0");
        CHECK(gst_pad_push(push0, a1) == GST_FLOW_OK, "ordered push a1");
        CHECK(gst_pad_push(push1, b0) == GST_FLOW_OK, "ordered push b0");
        CHECK(gst_pad_push(push1, b1) == GST_FLOW_OK, "ordered push b1");
        out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
        CHECK(out != NULL, "ordered first output");
        if (out) {
            CHECK(GST_BUFFER_PTS(out) == 0, "first output timestamp");
            CHECK(px_at(out, 8, 8, 1, 1, 0) > 100, "first output red");
            CHECK(px_at(out, 8, 8, 1, 1, 1) == 0, "first output no green");
            gst_buffer_unref(out);
        }
        out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
        CHECK(out != NULL, "ordered second output");
        if (out) {
            CHECK(GST_BUFFER_PTS(out) == GST_SECOND / 30, "second output timestamp");
            CHECK(px_at(out, 8, 8, 1, 1, 1) > 100, "second output green");
            gst_buffer_unref(out);
        }
        CHECK(ctx.segments == 1, "one initial output segment");
        CHECK(gst_pad_push_event(push0, gst_event_new_flush_start()), "flush start sink 0");
        CHECK(gst_pad_push_event(push1, gst_event_new_flush_start()), "flush start sink 1");
        CHECK(ctx.flush_starts == 1, "one downstream flush start for both sinks");
        CHECK(gst_pad_push_event(push0, gst_event_new_flush_stop(TRUE)), "flush stop sink 0");
        CHECK(ctx.flush_stops == 0, "peer still flushing keeps downstream closed");
        a0 = make_rgba(8, 8, 255, 0, 0, 255);
        if (a0)
            CHECK(gst_pad_push(push0, a0) == GST_FLOW_FLUSHING,
                  "first resumed sink cannot queue a frame before peer resumes");
        CHECK(g_async_queue_try_pop(ctx.q) == NULL, "no output during peer flush");
        CHECK(gst_pad_push_event(push1, gst_event_new_flush_stop(TRUE)), "flush stop sink 1");
        CHECK(ctx.flush_stops == 1, "one downstream flush stop after both sinks resume");
        {
            GstSegment seg;
            gst_segment_init(&seg, GST_FORMAT_TIME);
            CHECK(gst_pad_push_event(push0, gst_event_new_segment(&seg)), "new segment sink 0");
            CHECK(gst_pad_push_event(push1, gst_event_new_segment(&seg)), "new segment sink 1");
        }
        a0 = make_rgba(8, 8, 255, 0, 0, 255);
        b0 = make_rgba(8, 8, 0, 0, 255, 255);
        CHECK(a0 && b0, "post flush buffers allocated");
        if (a0 && b0) {
            CHECK(gst_pad_push(push0, a0) == GST_FLOW_OK, "post flush push a0");
            CHECK(gst_pad_push(push1, b0) == GST_FLOW_OK, "post flush push b0");
            out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
            CHECK(out != NULL, "post flush output");
            if (out)
                gst_buffer_unref(out);
            CHECK(ctx.segments == 2, "fresh output segment after flush");
        }
        /* A queued old-format frame must not be blended into the next caps
         * epoch, and downstream must see the new output caps first. */
        a0 = make_rgba(8, 8, 255, 0, 0, 255);
        if (a0)
            CHECK(gst_pad_push(push0, a0) == GST_FLOW_OK, "queue old-format frame");
        gst_caps_unref(caps);
        caps = rgba_caps(16, 16);
        CHECK(gst_pad_push_event(push0, gst_event_new_caps(gst_caps_ref(caps))), "new caps 0");
        CHECK(gst_pad_push_event(push1, gst_event_new_caps(gst_caps_ref(caps))), "new caps 1");
        a0 = make_rgba(16, 16, 255, 0, 0, 255);
        b0 = make_rgba(16, 16, 0, 0, 255, 255);
        CHECK(a0 && b0, "new-format buffers allocated");
        if (a0 && b0) {
            CHECK(gst_pad_push(push0, a0) == GST_FLOW_OK, "new-format push 0");
            CHECK(gst_pad_push(push1, b0) == GST_FLOW_OK, "new-format push 1");
            out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
            CHECK(out != NULL, "new-format output");
            if (out) {
                CHECK(px_at(out, 16, 16, 2, 2, 0) > 100, "new-format red");
                gst_buffer_unref(out);
            }
            CHECK(ctx.caps_count == 2 && ctx.width == 16, "renegotiated output caps");
        }
        gst_caps_unref(caps);
        caps = rgba_caps(24, 24);
        CHECK(gst_pad_push_event(push0, gst_event_new_caps(gst_caps_ref(caps))),
              "early new caps 0");
        a0 = make_rgba(24, 24, 255, 0, 0, 255);
        b0 = make_rgba(16, 16, 0, 0, 255, 255);
        CHECK(a0 && b0, "transition buffers allocated");
        if (a0 && b0) {
            CHECK(gst_pad_push(push0, a0) == GST_FLOW_OK, "new frame before peer caps");
            CHECK(gst_pad_push(push1, b0) == GST_FLOW_OK, "old peer frame during transition");
            out = g_async_queue_try_pop(ctx.q);
            CHECK(out == NULL, "no cross-format output during caps transition");
            if (out)
                gst_buffer_unref(out);
            CHECK(gst_pad_push_event(push1, gst_event_new_caps(gst_caps_ref(caps))),
                  "late new caps 1");
            b0 = make_rgba(24, 24, 0, 0, 255, 255);
            CHECK(b0 != NULL, "new peer frame allocated");
            if (b0) {
                CHECK(gst_pad_push(push1, b0) == GST_FLOW_OK, "new peer frame");
                out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
                CHECK(out != NULL, "new epoch output");
                if (out)
                    gst_buffer_unref(out);
                CHECK(ctx.caps_count == 3 && ctx.width == 24, "third output caps");
            }
        }
        CHECK(gst_element_set_state(b, GST_STATE_NULL) != GST_STATE_CHANGE_FAILURE, "restart stop");
        CHECK(gst_element_set_state(b, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
              "restart play");
        CHECK(push_preamble(push0, caps, "restarted-0"), "restart preamble 0");
        CHECK(push_preamble(push1, caps, "restarted-1"), "restart preamble 1");
        a0 = make_rgba(24, 24, 255, 0, 0, 255);
        b0 = make_rgba(24, 24, 0, 0, 255, 255);
        CHECK(a0 && b0, "restart buffers allocated");
        if (a0 && b0) {
            CHECK(gst_pad_push(push0, a0) == GST_FLOW_OK, "restart push 0");
            CHECK(gst_pad_push(push1, b0) == GST_FLOW_OK, "restart push 1");
            out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
            CHECK(out != NULL, "restart output");
            if (out)
                gst_buffer_unref(out);
            CHECK(ctx.stream_starts == 2, "new source stream after restart");
            CHECK(ctx.segments == 3, "new source segment after restart");
        }
        /* If one stream skips a timestamp, its peer's older frame must not
         * be blended with the next frame. */
        a0 = make_rgba(24, 24, 255, 0, 0, 255);
        b0 = make_rgba(24, 24, 0, 0, 255, 255);
        b1 = make_rgba(24, 24, 255, 255, 255, 255);
        CHECK(a0 && b0 && b1, "gap buffers allocated");
        if (a0 && b0 && b1) {
            GST_BUFFER_PTS(a0) = 2 * GST_SECOND / 30;
            GST_BUFFER_PTS(b0) = GST_SECOND / 30;
            GST_BUFFER_PTS(b1) = 2 * GST_SECOND / 30;
            CHECK(gst_pad_push(push0, a0) == GST_FLOW_OK, "push frame after gap");
            CHECK(gst_pad_push(push1, b0) == GST_FLOW_OK, "push stale peer frame");
            out = g_async_queue_try_pop(ctx.q);
            CHECK(out == NULL, "stale peer frame not blended");
            if (out)
                gst_buffer_unref(out);
            CHECK(gst_pad_push(push1, b1) == GST_FLOW_OK, "push aligned peer frame");
            out = g_async_queue_timeout_pop(ctx.q, (guint64)2000 * 1000);
            CHECK(out != NULL, "aligned output after gap");
            if (out) {
                CHECK(GST_BUFFER_PTS(out) == 2 * GST_SECOND / 30, "aligned output timestamp");
                CHECK(px_at(out, 24, 24, 2, 2, 0) > 230, "aligned peer color used");
                gst_buffer_unref(out);
            }
        }
    }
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
}

static void test_mixed_pixels_host(void)
{
    GstBuffer *out = run_red_blue(0.5f);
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

static void test_alpha_endpoints(void)
{
    GstBuffer *out = run_red_blue(0.0f);
    if (out) {
        CHECK(px_at(out, 32, 32, 4, 4, 0) == 0, "alpha 0 takes sink_1 red");
        CHECK(px_at(out, 32, 32, 4, 4, 2) == 255, "alpha 0 takes sink_1 blue");
        CHECK(px_at(out, 32, 32, 4, 4, 3) == 255, "alpha 0 keeps opacity");
        gst_buffer_unref(out);
    }
    out = run_red_blue(1.0f);
    if (out) {
        CHECK(px_at(out, 32, 32, 4, 4, 0) == 255, "alpha 1 takes sink_0 red");
        CHECK(px_at(out, 32, 32, 4, 4, 2) == 0, "alpha 1 takes sink_0 blue");
        CHECK(px_at(out, 32, 32, 4, 4, 3) == 255, "alpha 1 keeps opacity");
        gst_buffer_unref(out);
    }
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

static void test_caps_renegotiation_and_edges(void)
{
    GstElement *b = make_blender();
    if (!b)
        return;
    GstPad *sink0 = gst_element_get_static_pad(b, "sink_0");
    GstPad *sink1 = gst_element_get_static_pad(b, "sink_1");
    GstPad *src = gst_element_get_static_pad(b, "src");
    RecvCtx ctx = {0};
    ctx.q = g_async_queue_new();
    GstPad *push0 = make_push_pad("src0");
    GstPad *push1 = make_push_pad("src1");
    GstPad *recv = make_recv_pad(&ctx);

    CHECK(gst_pad_link(push0, sink0) == GST_PAD_LINK_OK, "edge link sink_0");
    CHECK(gst_pad_link(push1, sink1) == GST_PAD_LINK_OK, "edge link sink_1");
    CHECK(gst_pad_link(src, recv) == GST_PAD_LINK_OK, "edge link src");
    CHECK(gst_element_set_state(b, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "edge PLAYING");

    /* Caps queries on sink and src pads return template caps. */
    GstQuery *q_sink = gst_query_new_caps(NULL);
    CHECK(gst_pad_query(sink0, q_sink), "sink_0 caps query succeeds");
    gst_query_unref(q_sink);
    GstQuery *q_src = gst_query_new_caps(NULL);
    CHECK(gst_pad_query(src, q_src), "src caps query succeeds");
    gst_query_unref(q_src);

    /* Non-RGBA caps event is rejected cleanly. */
    GstCaps *nv12 =
        gst_caps_from_string("video/x-raw,format=NV12,width=32,height=32,framerate=30/1");
    CHECK(!gst_pad_send_event(sink0, gst_event_new_caps(nv12)), "non-RGBA caps rejected");
    gst_caps_unref(nv12);

    /* Valid RGBA caps + valid PTS with GST_CLOCK_TIME_NONE duration uses framerate tolerance. */
    GstCaps *c32 = rgba_caps(32, 32);
    CHECK(push_preamble(push0, c32, "edge-0"), "edge preamble 0");
    CHECK(push_preamble(push1, c32, "edge-1"), "edge preamble 1");
    GstBuffer *a = make_rgba(32, 32, 200, 0, 0, 255);
    GstBuffer *bb = make_rgba(32, 32, 0, 0, 200, 255);
    GST_BUFFER_PTS(a) = 100 * GST_MSECOND;
    GST_BUFFER_DURATION(a) = GST_CLOCK_TIME_NONE;
    GST_BUFFER_PTS(bb) = 100 * GST_MSECOND;
    GST_BUFFER_DURATION(bb) = GST_CLOCK_TIME_NONE;
    CHECK(gst_pad_push(push0, a) == GST_FLOW_OK, "push duration-none a");
    CHECK(gst_pad_push(push1, bb) == GST_FLOW_OK, "push duration-none b");
    GstBuffer *out = g_async_queue_timeout_pop(ctx.q, 2000 * 1000);
    CHECK(out != NULL, "duration-none pair blended");
    if (out)
        gst_buffer_unref(out);

    /* Renegotiating caps to a new resolution clears pending frames and continues cleanly. */
    GstCaps *c16 = rgba_caps(16, 16);
    CHECK(gst_pad_push_event(push0, gst_event_new_caps(c16)), "renegotiate sink_0 to 16x16");
    CHECK(gst_pad_push_event(push1, gst_event_new_caps(c16)), "renegotiate sink_1 to 16x16");
    GstBuffer *a2 = make_rgba(16, 16, 100, 100, 100, 255);
    GstBuffer *b2 = make_rgba(16, 16, 100, 100, 100, 255);
    CHECK(gst_pad_push(push0, a2) == GST_FLOW_OK, "push 16x16 a");
    CHECK(gst_pad_push(push1, b2) == GST_FLOW_OK, "push 16x16 b");
    out = g_async_queue_timeout_pop(ctx.q, 2000 * 1000);
    CHECK(out != NULL, "renegotiated 16x16 pair blended");
    if (out)
        gst_buffer_unref(out);

    /* Exceeding pending queue limit (64) on one stalled branch returns GST_FLOW_ERROR. */
    GstFlowReturn last = GST_FLOW_OK;
    for (int i = 0; i < 70; i++) {
        GstBuffer *stall = make_rgba(16, 16, 10, 20, 30, 255);
        last = gst_pad_push(push0, stall);
        if (last != GST_FLOW_OK)
            break;
    }
    CHECK(last == GST_FLOW_ERROR, "stalled peer queue overflow returns GST_FLOW_ERROR");

    /* Flush start + flush stop clears stalled frames cleanly. */
    CHECK(gst_pad_push_event(push0, gst_event_new_flush_start()), "flush start 0");
    CHECK(gst_pad_push_event(push1, gst_event_new_flush_start()), "flush start 1");
    CHECK(gst_pad_push_event(push0, gst_event_new_flush_stop(TRUE)), "flush stop 0");
    CHECK(gst_pad_push_event(push1, gst_event_new_flush_stop(TRUE)), "flush stop 1");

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
    gst_caps_unref(c32);
    gst_caps_unref(c16);
    g_async_queue_unref(ctx.q);
    gst_object_unref(b);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvblender_register(NULL), "register nvblender");
    test_factory();
    test_properties_exist();
    test_property_defaults();
    test_mixed_pixels_host();
    test_alpha_endpoints();
    test_ordered_pairs();
    test_pipeline_mixed();
    test_caps_renegotiation_and_edges();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvblender: all checks passed\n");
    return 0;
}
