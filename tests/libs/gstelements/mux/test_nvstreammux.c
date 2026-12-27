/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests for nvstreammux / nvstreamdemux (packet B3).
 * Derived from gstnvstreammux.cpp g_param_spec_* installs, MUX-CONTRACT.md,
 * and B3 v1 subset (batch-size, batched-push-timeout, width/height, NvDsBatchMeta)
 * BEFORE implementation.
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include "gstnvstreammux.h"
#include "gstnvstreamdemux.h"
#include "mux_blit.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static GstElement *make_mux(void)
{
    GstElement *e = gst_element_factory_make("nvstreammux", NULL);
    CHECK(e != NULL, "factory nvstreammux");
    return e;
}

static GstElement *make_demux(void)
{
    GstElement *e = gst_element_factory_make("nvstreamdemux", NULL);
    CHECK(e != NULL, "factory nvstreamdemux");
    return e;
}

static void test_factory(void)
{
    GstElement *mux = make_mux();
    GstElement *demux = make_demux();
    if (mux) {
        CHECK(g_strcmp0(G_OBJECT_TYPE_NAME(mux), "GstNvStreamMux") == 0, "mux GType");
        gst_object_unref(mux);
    }
    if (demux) {
        CHECK(g_strcmp0(G_OBJECT_TYPE_NAME(demux), "GstNvStreamDemux") == 0, "demux GType");
        gst_object_unref(demux);
    }
}

static void test_properties_exist(void)
{
    GstElement *e = make_mux();
    if (!e)
        return;
    static const char *names[] = {"batch-size",
                                  "batched-push-timeout",
                                  "num-surfaces-per-frame",
                                  "config-file-path",
                                  "attach-sys-ts",
                                  "max-latency",
                                  "sync-inputs",
                                  "frame-num-reset-on-eos",
                                  "frame-num-reset-on-stream-reset",
                                  "frame-duration",
                                  "drop-pipeline-eos",
                                  "width",
                                  "height",
                                  "live-source",
                                  "enable-padding",
                                  "gpu-id",
                                  "nvbuf-memory-type",
                                  "buffer-pool-size",
                                  "compute-hw",
                                  "interpolation-method"};
    for (int i = 0; i < (int)G_N_ELEMENTS(names); i++) {
        GParamSpec *ps = g_object_class_find_property(G_OBJECT_GET_CLASS(e), names[i]);
        CHECK(ps != NULL, names[i]);
    }
    gst_object_unref(e);
}

static void test_property_defaults(void)
{
    GstElement *e = make_mux();
    if (!e)
        return;
    guint batch = 99, nsurf = 99, width = 0, height = 0;
    gint timeout = 0;
    gboolean attach = FALSE, sync = TRUE, reset_eos = TRUE, reset_stream = TRUE, drop_eos = TRUE;
    guint64 max_lat = 1, frame_dur = 0;
    gchar *cfg = (gchar *)"unset";
    g_object_get(e, "batch-size", &batch, "batched-push-timeout", &timeout,
                 "num-surfaces-per-frame", &nsurf, "config-file-path", &cfg, "attach-sys-ts",
                 &attach, "max-latency", &max_lat, "sync-inputs", &sync, "frame-num-reset-on-eos",
                 &reset_eos, "frame-num-reset-on-stream-reset", &reset_stream, "frame-duration",
                 &frame_dur, "drop-pipeline-eos", &drop_eos, "width", &width, "height", &height,
                 NULL);
    CHECK(batch == 0, "batch-size default 0");
    CHECK(timeout == 33000, "batched-push-timeout default 33000");
    CHECK(nsurf == 1, "num-surfaces-per-frame default 1");
    CHECK(cfg == NULL, "config-file-path default NULL");
    CHECK(attach == TRUE, "attach-sys-ts default TRUE");
    CHECK(max_lat == 0, "max-latency default 0");
    CHECK(sync == FALSE, "sync-inputs default FALSE");
    CHECK(reset_eos == FALSE, "frame-num-reset-on-eos default FALSE");
    CHECK(reset_stream == FALSE, "frame-num-reset-on-stream-reset default FALSE");
    CHECK(frame_dur == GST_CLOCK_TIME_NONE, "frame-duration default CLOCK_TIME_NONE");
    CHECK(drop_eos == FALSE, "drop-pipeline-eos default FALSE");
    CHECK(width == 1280, "width default 1280");
    CHECK(height == 720, "height default 720");
    g_object_set(e, "batched-push-timeout", -1, NULL);
    g_object_get(e, "batched-push-timeout", &timeout, NULL);
    CHECK(timeout == -1, "batched-push-timeout accepts infinite wait");
    g_free(cfg);
    gst_object_unref(e);
}

/* Classic nvstreammux contract: source PTS for live input, aspect-ratio
 * preservation with black bands, and selected output-device/memory fields.
 * Source: NVIDIA DeepStream Gst-nvstreammux public property documentation. */
static void test_classic_property_defaults(void)
{
    GstElement *mux = make_mux();
    gboolean live = TRUE, padding = TRUE;
    guint gpu = 99, memory = 99, pool = 0, compute = 99, interpolation = 99;
    if (!mux)
        return;
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(mux), "nvbuf-memory-type")) {
        g_object_get(mux, "live-source", &live, "enable-padding", &padding, "gpu-id", &gpu,
                     "nvbuf-memory-type", &memory, "buffer-pool-size", &pool, "compute-hw",
                     &compute, "interpolation-method", &interpolation, NULL);
        CHECK(!live, "classic live-source defaults false");
        CHECK(!padding, "classic enable-padding defaults false");
        CHECK(gpu == 0, "classic gpu-id defaults zero");
        CHECK(memory == 0, "classic nvbuf-memory-type defaults zero");
        CHECK(pool == 4, "classic buffer-pool-size defaults four");
        CHECK(compute == 0, "classic compute-hw defaults to automatic");
        CHECK(interpolation == 6, "classic interpolation-method defaults to default");
        g_object_set(mux, "live-source", TRUE, "enable-padding", TRUE, "gpu-id", 0u,
                     "nvbuf-memory-type", 1u, "buffer-pool-size", 2u, "compute-hw", 2u,
                     "interpolation-method", 1u, NULL);
        g_object_get(mux, "live-source", &live, "enable-padding", &padding, "gpu-id", &gpu,
                     "nvbuf-memory-type", &memory, "buffer-pool-size", &pool, "compute-hw",
                     &compute, "interpolation-method", &interpolation, NULL);
        CHECK(live && padding && gpu == 0 && memory == 1 && pool == 2 && compute == 2 &&
                  interpolation == 1,
              "classic properties round-trip");
    }
    gst_object_unref(mux);
}

static void test_request_pads(void)
{
    GstElement *mux = make_mux();
    GstElement *demux = make_demux();
    if (!mux || !demux)
        return;
    GstPad *src = gst_element_get_static_pad(mux, "src");
    CHECK(src != NULL, "mux src pad");
    GstPad *sink0 = gst_element_request_pad_simple(mux, "sink_0");
    CHECK(sink0 != NULL, "mux sink_0");
    CHECK(g_strcmp0(GST_PAD_NAME(sink0), "sink_0") == 0, "mux sink_0 name");
    GstPad *dsink = gst_element_get_static_pad(demux, "sink");
    CHECK(dsink != NULL, "demux sink");
    GstPad *dsrc = gst_element_request_pad_simple(demux, "src_0");
    CHECK(dsrc != NULL, "demux src_0");
    if (src)
        gst_object_unref(src);
    if (sink0)
        gst_object_unref(sink0);
    if (dsink)
        gst_object_unref(dsink);
    if (dsrc)
        gst_object_unref(dsrc);
    gst_object_unref(mux);
    gst_object_unref(demux);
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

static GstPad *make_push_pad(void)
{
    GstPad *pad = gst_pad_new("src", GST_PAD_SRC);
    gst_pad_set_active(pad, TRUE);
    return pad;
}

static GstCaps *nv12_caps(gint w, gint h)
{
    return gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT,
                               w, "height", G_TYPE_INT, h, "framerate", GST_TYPE_FRACTION, 30, 1,
                               NULL);
}

static GstCaps *nv12_nvmm_caps(gint w, gint h)
{
    GstCaps *caps = nv12_caps(w, h);
    gst_caps_set_features(caps, 0, gst_caps_features_from_string("memory:NVMM"));
    return caps;
}

static GstBuffer *make_nv12_buffer(gint w, gint h, guint8 yval)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, w, h);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    GstVideoFrame f;
    if (gst_video_frame_map(&f, &info, buf, GST_MAP_WRITE)) {
        guint8 *y = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
        gint ys = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 0);
        for (gint row = 0; row < h; row++)
            memset(y + row * ys, yval, (size_t)w);
        guint8 *uv = GST_VIDEO_FRAME_PLANE_DATA(&f, 1);
        gint uvs = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&f, 1);
        for (gint row = 0; row < h / 2; row++)
            memset(uv + row * uvs, 128, (size_t)w);
        gst_video_frame_unmap(&f);
    }
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

static gboolean push_preamble(GstPad *src, GstCaps *caps)
{
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    if (!gst_pad_push_event(src, gst_event_new_stream_start("b3-mux")))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_caps(gst_caps_ref(caps))))
        return FALSE;
    if (!gst_pad_push_event(src, gst_event_new_segment(&seg)))
        return FALSE;
    return TRUE;
}

static GstBuffer *wait_buf(GAsyncQueue *q, guint timeout_ms)
{
    return g_async_queue_timeout_pop(q, (guint64)timeout_ms * 1000);
}

static void teardown_pads(GstPad *push, GstPad *recv, GstElement *elem)
{
    if (elem)
        gst_element_set_state(elem, GST_STATE_NULL);
    if (push) {
        gst_pad_set_active(push, FALSE);
        gst_object_unref(push);
    }
    if (recv) {
        gst_pad_set_active(recv, FALSE);
        gst_object_unref(recv);
    }
    if (elem)
        gst_object_unref(elem);
}

static GstBuffer *run_classic_one(gboolean live, gboolean padding, guint gpu, guint memory,
                                  gint in_w, gint in_h, GstClockTime input_pts)
{
    GstElement *mux = make_mux();
    GstPad *sink, *msrc, *push, *recv;
    RecvCtx ctx;
    GstCaps *caps;
    GstBuffer *in, *out;
    if (!mux)
        return NULL;
    g_object_set(mux, "batch-size", 1u, "width", 16u, "height", 16u, "live-source", live,
                 "enable-padding", padding, "gpu-id", gpu, "nvbuf-memory-type", memory, NULL);
    sink = gst_element_request_pad_simple(mux, "sink_0");
    msrc = gst_element_get_static_pad(mux, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "classic input link");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "classic output link");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "classic mux playing");
    caps = nv12_caps(in_w, in_h);
    CHECK(push_preamble(push, caps), "classic preamble");
    in = make_nv12_buffer(in_w, in_h, 80);
    GST_BUFFER_PTS(in) = input_pts;
    CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "classic buffer push");
    out = wait_buf(ctx.q, 2000);
    CHECK(out != NULL, "classic mux emitted");
    gst_caps_unref(caps);
    gst_object_unref(sink);
    gst_object_unref(msrc);
    g_async_queue_unref(ctx.q);
    teardown_pads(push, recv, mux);
    return out;
}

static void test_classic_live_source_pts(void)
{
    GstBuffer *live = run_classic_one(TRUE, FALSE, 0, 0, 16, 8, 5 * GST_SECOND);
    GstBuffer *file = run_classic_one(FALSE, FALSE, 0, 0, 16, 8, 5 * GST_SECOND);
    if (live) {
        CHECK(GST_BUFFER_PTS(live) == 5 * GST_SECOND,
              "live batch PTS is the last copied input PTS");
        gst_buffer_unref(live);
    }
    if (file) {
        CHECK(GST_BUFFER_PTS(file) == 0, "non-live batch uses mux timeline");
        gst_buffer_unref(file);
    }
}

static void test_classic_padding_and_memory(void)
{
    GstBuffer *out = run_classic_one(FALSE, TRUE, 1, 1, 16, 8, 0);
    GstVideoInfo info;
    GstVideoFrame frame = {0};
    NvBufSurface *surface;
    if (!out)
        return;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 16, 16);
    CHECK(gst_video_frame_map(&frame, &info, out, GST_MAP_READ), "padded output maps as video");
    if (frame.buffer) {
        guint8 *y = GST_VIDEO_FRAME_PLANE_DATA(&frame, 0);
        gint stride = (gint)GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
        CHECK(y[0] == 16 && y[15 * stride] == 16, "top and bottom letterbox bars are black");
        CHECK(y[4 * stride] == 80 && y[11 * stride] == 80,
              "center keeps source pixels without stretch");
        gst_video_frame_unmap(&frame);
    }
    surface = gst_nv_buffer_peek_surface(out);
    CHECK(surface != NULL, "padded output carries NvBufSurface");
    if (surface) {
        CHECK(surface->gpuId == 1, "classic gpu-id reaches output surface allocation");
        CHECK(surface->memType == NVBUF_MEM_CUDA_PINNED || surface->memType == NVBUF_MEM_SYSTEM,
              "pinned request is honored or explicitly falls back without VA");
    }
    gst_buffer_unref(out);

    out = run_classic_one(FALSE, TRUE, 1, 1, 8, 16, 0);
    if (!out)
        return;
    memset(&frame, 0, sizeof(frame));
    CHECK(gst_video_frame_map(&frame, &info, out, GST_MAP_READ),
          "pillarboxed output maps as video");
    if (frame.buffer) {
        guint8 *y = GST_VIDEO_FRAME_PLANE_DATA(&frame, 0);
        CHECK(y[0] == 16 && y[15] == 16, "left and right pillarbox bars are black");
        CHECK(y[4] == 80 && y[11] == 80, "pillarbox center keeps source pixels");
        gst_video_frame_unmap(&frame);
    }
    gst_buffer_unref(out);
}

static void test_batch_size_one_push_pull(void)
{
    GstElement *mux = make_mux();
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 1, "width", 16, "height", 16, "batched-push-timeout", 33000,
                 NULL);
    GstPad *sink = gst_element_request_pad_simple(mux, "sink_0");
    CHECK(sink != NULL, "request sink_0");
    GstPad *msrc = gst_element_get_static_pad(mux, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link into mux sink_0");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "link mux src");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(16, 16);
    CHECK(push_preamble(push, caps), "preamble");
    GstBuffer *in = make_nv12_buffer(16, 16, 16);
    CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push buffer");
    GstBuffer *out = wait_buf(ctx.q, 2000);
    CHECK(out != NULL, "pulled batched buffer");
    if (out) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
        CHECK(bm != NULL, "NvDsBatchMeta attached");
        if (bm) {
            CHECK(bm->num_frames_in_batch == 1, "num_frames_in_batch == 1");
            NvDsFrameMeta *fm = nvds_get_nth_frame_meta(bm->frame_meta_list, 0);
            CHECK(fm != NULL, "frame meta");
            if (fm) {
                CHECK(fm->source_id == 0, "source-id from sink_0");
                CHECK(fm->pad_index == 0, "pad_index from sink_0");
                CHECK(fm->frame_num == 0, "frame-num starts at 0");
            }
        }
        gst_buffer_unref(out);
    }
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    if (sink)
        gst_object_unref(sink);
    if (msrc)
        gst_object_unref(msrc);
    teardown_pads(push, recv, mux);
}

typedef struct {
    GAsyncQueue *q;
    gint flush_stops;
    gint buffers_without_segment;
} FlushRecvCtx;

static GstFlowReturn flush_recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    FlushRecvCtx *ctx = gst_pad_get_element_private(pad);
    GstEvent *seg = gst_pad_get_sticky_event(pad, GST_EVENT_SEGMENT, 0);
    (void)parent;
    if (seg)
        gst_event_unref(seg);
    else
        g_atomic_int_inc(&ctx->buffers_without_segment);
    g_async_queue_push(ctx->q, buf);
    return GST_FLOW_OK;
}

static gboolean flush_recv_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    FlushRecvCtx *ctx = gst_pad_get_element_private(pad);
    (void)parent;
    if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_STOP)
        g_atomic_int_inc(&ctx->flush_stops);
    gst_event_unref(event);
    return TRUE;
}

/* deepstream_rt_src_add_del (C and Python) stops one source by setting its bin
 * to NULL, sending FLUSH_STOP into that source's mux sink pad and releasing
 * the pad. DS's mux handles that flush for the one stream only
 * (gst-nvmultistream2/gstnvstreammux.cpp sink_event: FLUSH_STOP goes to
 * NvStreamMux::handle_flush_stop for its stream_index and is unreffed). The
 * other streams keep batching, and downstream keeps its segment. */
static void test_pad_flush_stop_stays_on_its_pad(void)
{
    GstElement *mux = make_mux();
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 1, "width", 16, "height", 16, "batched-push-timeout", 33000,
                 NULL);
    GstPad *sink0 = gst_element_request_pad_simple(mux, "sink_0");
    GstPad *sink1 = gst_element_request_pad_simple(mux, "sink_1");
    GstPad *msrc = gst_element_get_static_pad(mux, "src");
    FlushRecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push0 = make_push_pad();
    GstPad *push1 = make_push_pad();
    GstPad *recv = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(recv, &ctx);
    gst_pad_set_chain_function(recv, flush_recv_chain);
    gst_pad_set_event_function(recv, flush_recv_event);
    gst_pad_set_active(recv, TRUE);
    CHECK(gst_pad_link(push0, sink0) == GST_PAD_LINK_OK, "link into mux sink_0");
    CHECK(gst_pad_link(push1, sink1) == GST_PAD_LINK_OK, "link into mux sink_1");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "link mux src");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(16, 16);
    CHECK(push_preamble(push0, caps), "preamble sink_0");
    CHECK(push_preamble(push1, caps), "preamble sink_1");
    CHECK(gst_pad_push(push0, make_nv12_buffer(16, 16, 16)) == GST_FLOW_OK, "push sink_0");
    CHECK(gst_pad_push(push1, make_nv12_buffer(16, 16, 32)) == GST_FLOW_OK, "push sink_1");
    for (int i = 0; i < 2; i++) {
        GstBuffer *out = wait_buf(ctx.q, 2000);
        CHECK(out != NULL, "batch before the flush");
        if (out)
            gst_buffer_unref(out);
    }

    CHECK(gst_pad_send_event(sink1, gst_event_new_flush_stop(FALSE)), "FLUSH_STOP into sink_1");
    gst_pad_unlink(push1, sink1);
    gst_element_release_request_pad(mux, sink1);

    GstBuffer *in = make_nv12_buffer(16, 16, 48);
    GST_BUFFER_PTS(in) = GST_SECOND / 30;
    CHECK(gst_pad_push(push0, in) == GST_FLOW_OK, "push sink_0 after the flush");
    GstBuffer *out = wait_buf(ctx.q, 2000);
    CHECK(out != NULL, "sink_0 still batches after sink_1 flushed");
    if (out) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
        NvDsFrameMeta *fm = bm ? nvds_get_nth_frame_meta(bm->frame_meta_list, 0) : NULL;
        CHECK(fm && fm->source_id == 0, "batch after the flush is sink_0's frame");
        gst_buffer_unref(out);
    }
    CHECK(g_atomic_int_get(&ctx.flush_stops) == 0, "one pad's FLUSH_STOP stays in the mux");
    CHECK(g_atomic_int_get(&ctx.buffers_without_segment) == 0,
          "every batch reaches downstream after a segment");

    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    gst_object_unref(sink0);
    gst_object_unref(sink1);
    gst_object_unref(msrc);
    gst_pad_set_active(push1, FALSE);
    gst_object_unref(push1);
    teardown_pads(push0, recv, mux);
}

/* NVMM on the sink caps event stays on the video src. Plain sinks stay plain. */
static void test_nvmm_sink_caps_reach_src(void)
{
    GstElement *mux = make_mux();
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 1, "width", 16, "height", 16, "batched-push-timeout", 33000,
                 NULL);
    GstPad *sink = gst_element_request_pad_simple(mux, "sink_0");
    GstPad *msrc = gst_element_get_static_pad(mux, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link nvmm sink");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "link nvmm src");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_nvmm_caps(16, 16);
    CHECK(push_preamble(push, caps), "nvmm preamble");
    GstCaps *cur = gst_pad_get_current_caps(msrc);
    gchar *text = cur ? gst_caps_to_string(cur) : NULL;
    CHECK(text && strstr(text, "memory:NVMM") != NULL, "video src keeps memory:NVMM");
    g_free(text);
    if (cur)
        gst_caps_unref(cur);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    if (sink)
        gst_object_unref(sink);
    if (msrc)
        gst_object_unref(msrc);
    teardown_pads(push, recv, mux);

    mux = make_mux();
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 1, "width", 16, "height", 16, "batched-push-timeout", 33000,
                 NULL);
    sink = gst_element_request_pad_simple(mux, "sink_0");
    msrc = gst_element_get_static_pad(mux, "src");
    ctx.q = g_async_queue_new();
    push = make_push_pad();
    recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link plain sink");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "link plain src");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "plain playing");
    caps = nv12_caps(16, 16);
    CHECK(push_preamble(push, caps), "plain preamble");
    cur = gst_pad_get_current_caps(msrc);
    text = cur ? gst_caps_to_string(cur) : NULL;
    CHECK(text && strstr(text, "video/x-raw") != NULL, "plain src is video/x-raw");
    CHECK(text && strstr(text, "memory:") == NULL, "plain sink does not gain a memory feature");
    g_free(text);
    if (cur)
        gst_caps_unref(cur);
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    if (sink)
        gst_object_unref(sink);
    if (msrc)
        gst_object_unref(msrc);
    teardown_pads(push, recv, mux);
}

static void test_mux_output_maps_as_video(void)
{
    GstElement *mux = make_mux();
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 1, "width", 16, "height", 16, "batched-push-timeout", 33000,
                 NULL);
    GstPad *sink = gst_element_request_pad_simple(mux, "sink_0");
    GstPad *msrc = gst_element_get_static_pad(mux, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link into mux sink_0");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "link mux src");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(16, 16);
    CHECK(push_preamble(push, caps), "preamble");
    GstBuffer *in = make_nv12_buffer(16, 16, 77);
    CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push buffer");
    GstBuffer *out = wait_buf(ctx.q, 2000);
    CHECK(out != NULL, "pulled batched buffer");
    if (out) {
        GstVideoInfo info;
        GstVideoFrame f;
        gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 16, 16);
        NvBufSurface *s = gst_nv_buffer_peek_surface(out);
        if (s && s->memType == NVBUF_MEM_CUDA_DEVICE) {
            CHECK(NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_READ) == 0,
                  "CUDA_DEVICE mux output maps through NvBufSurface");
            guint8 *y = (guint8 *)s->surfaceList[0].mappedAddr.addr[0];
            CHECK(y != NULL && y[0] == 77, "Y plane preserved through mux blit");
            NvBufSurfaceUnMap(s, 0, 0);
        }
        else if (gst_video_frame_map(&f, &info, out, GST_MAP_READ)) {
            guint8 *y = GST_VIDEO_FRAME_PLANE_DATA(&f, 0);
            CHECK(y != NULL && y[0] == 77, "host Y plane preserved through mux blit");
            gst_video_frame_unmap(&f);
        }
        else {
            CHECK(0, "host mux output maps as GstVideoFrame");
        }
        CHECK(gst_buffer_get_video_meta(out) != NULL, "GstVideoMeta on mux output");
        CHECK(s != NULL, "mux output carries NvBufSurface (qdata/meta)");
        /* A render node can belong to another GPU vendor, and a CPU build
         * has no device allocator. Require device output only when the
         * public allocator can actually create a device surface here. */
        NvBufSurfaceCreateParams probe_params = {0};
        probe_params.width = probe_params.height = 16;
        probe_params.colorFormat = NVBUF_COLOR_FORMAT_NV12;
        probe_params.layout = NVBUF_LAYOUT_PITCH;
        probe_params.memType = NVBUF_MEM_CUDA_DEVICE;
        NvBufSurface *probe = NULL;
        if (NvBufSurfaceCreate(&probe, 1, &probe_params) == 0) {
            CHECK(s && s->memType == NVBUF_MEM_CUDA_DEVICE,
                  "mux uses device memory when the device allocator is available");
            NvBufSurfaceDestroy(probe);
        }
        gst_buffer_unref(out);
    }
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    if (sink)
        gst_object_unref(sink);
    if (msrc)
        gst_object_unref(msrc);
    teardown_pads(push, recv, mux);
}

static void test_classic_output_surface_reuse(void)
{
    GstElement *mux = make_mux();
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 1u, "width", 16u, "height", 16u, "buffer-pool-size", 1u, NULL);
    GstPad *sink = gst_element_request_pad_simple(mux, "sink_0");
    GstPad *msrc = gst_element_get_static_pad(mux, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "reuse input link");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "reuse output link");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "reuse mux playing");
    GstCaps *caps = nv12_caps(16, 16);
    CHECK(push_preamble(push, caps), "reuse stream preamble");
    NvBufSurface *first = NULL;
    for (guint i = 0; i < 2; i++) {
        GstBuffer *in = make_nv12_buffer(16, 16, (guint8)(70 + i));
        GST_BUFFER_PTS(in) = i * GST_SECOND;
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "reuse input frame pushed");
        GstBuffer *out = wait_buf(ctx.q, 2000);
        CHECK(out != NULL, "reuse output frame received");
        if (out) {
            NvBufSurface *surface = gst_nv_buffer_peek_surface(out);
            CHECK(surface != NULL, "pooled output has NvBufSurface");
            if (i == 0)
                first = surface;
            else
                CHECK(surface == first, "buffer-pool-size reuses output surface after release");
            gst_buffer_unref(out);
        }
    }
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    if (sink)
        gst_object_unref(sink);
    if (msrc)
        gst_object_unref(msrc);
    teardown_pads(push, recv, mux);
}

static void destroy_surface(gpointer data)
{
    NvBufSurfaceDestroy(data);
}

/* Device frames in, a device batch out: the NVMM output maps to an NvBufSurface
 * holding the input pixels. Without a GPU the surfaces are host memory, which
 * MAINSTREAM_CPU_NVMM_ALIAS=1 opts into. */
static void test_device_frame_batch_descriptor(void)
{
    g_setenv("MAINSTREAM_CPU_NVMM_ALIAS", "1", TRUE);
    GstElement *mux = make_mux();
    if (!mux)
        return;
    g_object_set(mux, "batch-size", 1u, "width", 16u, "height", 16u, NULL);
    GstPad *sink = gst_element_request_pad_simple(mux, "sink_0");
    GstPad *msrc = gst_element_get_static_pad(mux, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "device input link");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "device output link");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_nvmm_caps(16, 16);
    CHECK(push_preamble(push, caps), "device stream preamble");

    NvBufSurfaceCreateParams p = {0};
    p.width = p.height = 16;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_CUDA_DEVICE;
    NvBufSurface *frame = NULL;
    CHECK(NvBufSurfaceCreate(&frame, 1, &p) == 0, "create a device frame");
    if (frame) {
        frame->numFilled = 1;
        CHECK(NvBufSurfaceMemSet(frame, 0, 0, 77) == 0 && NvBufSurfaceMemSet(frame, 0, 1, 128) == 0,
              "fill the device frame");
        GstBuffer *in = gst_buffer_new_wrapped_full(0, frame, sizeof(*frame), 0, sizeof(*frame),
                                                    frame, destroy_surface);
        gst_mini_object_set_qdata(GST_MINI_OBJECT_CAST(in),
                                  g_quark_from_static_string("nvbufsurface"), frame, NULL);
        GST_BUFFER_PTS(in) = 0;
        CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push the device frame");
        GstBuffer *out = wait_buf(ctx.q, 2000);
        GstMapInfo map = GST_MAP_INFO_INIT;
        CHECK(out && gst_buffer_map(out, &map, GST_MAP_READ), "map the batch");
        CHECK(map.size == sizeof(NvBufSurface), "the batch maps to a surface descriptor");
        if (map.size == sizeof(NvBufSurface)) {
            NvBufSurface *s = (NvBufSurface *)map.data;
            CHECK(s->numFilled == 1 && s->memType == NVBUF_MEM_CUDA_DEVICE, "one device frame");
            CHECK(NvBufSurfaceMap(s, 0, 0, NVBUF_MAP_READ) == 0, "map the batched frame");
            const guint8 *y = s->surfaceList[0].mappedAddr.addr[0];
            CHECK(y && y[0] == 77 && y[15 * s->surfaceList[0].planeParams.pitch[0] + 15] == 77,
                  "the batch holds the input pixels");
            NvBufSurfaceUnMap(s, 0, 0);
        }
        if (map.memory)
            gst_buffer_unmap(out, &map);
        if (out)
            gst_buffer_unref(out);
    }
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    if (sink)
        gst_object_unref(sink);
    if (msrc)
        gst_object_unref(msrc);
    teardown_pads(push, recv, mux);
    g_unsetenv("MAINSTREAM_CPU_NVMM_ALIAS");
}

static guint8 scale_rgba_one_pixel(guint interpolation)
{
    GstVideoInfo info;
    GstVideoFrame frame = {0};
    GstBuffer *input;
    NvBufSurfaceCreateParams params = {0};
    NvBufSurface *output = NULL;
    guint8 result = 0;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, 2, 2);
    input = gst_buffer_new_allocate(NULL, info.size, NULL);
    if (!gst_video_frame_map(&frame, &info, input, GST_MAP_WRITE)) {
        gst_buffer_unref(input);
        return 0;
    }
    guint8 *pixels = GST_VIDEO_FRAME_PLANE_DATA(&frame, 0);
    gint stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
    pixels[0] = pixels[1] = pixels[2] = 0;
    pixels[4] = pixels[5] = pixels[6] = 100;
    pixels[stride] = pixels[stride + 1] = pixels[stride + 2] = 200;
    pixels[stride + 4] = pixels[stride + 5] = pixels[stride + 6] = 255;
    pixels[3] = pixels[7] = pixels[stride + 3] = pixels[stride + 7] = 255;
    params.width = params.height = 1;
    params.colorFormat = NVBUF_COLOR_FORMAT_RGBA;
    params.layout = NVBUF_LAYOUT_PITCH;
    params.memType = NVBUF_MEM_SYSTEM;
    if (NvBufSurfaceCreate(&output, 1, &params) == 0) {
        output->numFilled = 1;
        if (gst_nv_mux_blit_frame(&frame, output, 0, FALSE, interpolation) &&
            NvBufSurfaceMap(output, 0, -1, NVBUF_MAP_READ) == 0) {
            result = ((guint8 *)output->surfaceList[0].mappedAddr.addr[0])[0];
            NvBufSurfaceUnMap(output, 0, -1);
        }
        NvBufSurfaceDestroy(output);
    }
    gst_video_frame_unmap(&frame);
    gst_buffer_unref(input);
    return result;
}

static void test_classic_interpolation_method(void)
{
    guint8 nearest = scale_rgba_one_pixel(0);
    guint8 bilinear = scale_rgba_one_pixel(1);
    CHECK(nearest == 255, "nearest interpolation samples upper-right pixel");
    CHECK(bilinear >= 138 && bilinear <= 140,
          "bilinear interpolation blends the four source pixels");
}

static void test_timeout_partial_batch(void)
{
    GstElement *mux = make_mux();
    if (!mux)
        return;
    /* batch-size=2, one buffer, timeout must flush the partial batch */
    g_object_set(mux, "batch-size", 2, "width", 16, "height", 16, "batched-push-timeout", 5000,
                 NULL);
    GstPad *sink = gst_element_request_pad_simple(mux, "sink_0");
    GstPad *msrc = gst_element_get_static_pad(mux, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink_0");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(16, 16);
    CHECK(push_preamble(push, caps), "preamble");
    GstBuffer *in = make_nv12_buffer(16, 16, 80);
    CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push first of two");
    GstBuffer *out = wait_buf(ctx.q, 2000);
    CHECK(out != NULL, "timeout emitted partial batch");
    if (out) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
        CHECK(bm != NULL, "batch meta on timeout path");
        if (bm)
            CHECK(bm->num_frames_in_batch == 1, "partial batch has 1 frame");
        gst_buffer_unref(out);
    }
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    if (sink)
        gst_object_unref(sink);
    if (msrc)
        gst_object_unref(msrc);
    teardown_pads(push, recv, mux);
}

static void nvbuf_destroy_notify(gpointer p)
{
    NvBufSurfaceDestroy((NvBufSurface *)p);
}

static GstBuffer *make_nvds_batch_buffer(guint pad_index, guint source_id, gint frame_num)
{
    NvBufSurfaceCreateParams p;
    memset(&p, 0, sizeof(p));
    p.width = 16;
    p.height = 16;
    p.colorFormat = NVBUF_COLOR_FORMAT_NV12;
    p.layout = NVBUF_LAYOUT_PITCH;
    p.memType = NVBUF_MEM_SYSTEM;
    NvBufSurface *surf = NULL;
    if (NvBufSurfaceCreate(&surf, 1, &p) != 0)
        return NULL;
    surf->numFilled = 1;
    GstBuffer *buf = gst_buffer_new_wrapped_full(0, surf, sizeof(NvBufSurface), 0,
                                                 sizeof(NvBufSurface), surf, nvbuf_destroy_notify);
    NvDsBatchMeta *bm = nvds_create_batch_meta(1);
    NvDsFrameMeta *fm = nvds_acquire_frame_meta_from_pool(bm);
    fm->pad_index = pad_index;
    fm->source_id = source_id;
    fm->frame_num = frame_num;
    fm->batch_id = 0;
    nvds_add_frame_meta_to_batch(bm, fm);
    NvDsMeta *m = gst_buffer_add_nvds_meta(buf, bm, NULL, nvds_batch_meta_copy_func,
                                           nvds_batch_meta_release_func);
    if (m)
        m->meta_type = NVDS_BATCH_GST_META;
    GST_BUFFER_PTS(buf) = 0;
    return buf;
}

static void test_demux_splits_batch(void)
{
    GstElement *demux = make_demux();
    if (!demux)
        return;
    GstPad *dsink = gst_element_get_static_pad(demux, "sink");
    GstPad *dsrc = gst_element_request_pad_simple(demux, "src_0");
    CHECK(dsrc != NULL, "demux src_0");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, dsink) == GST_PAD_LINK_OK, "link demux sink");
    CHECK(gst_pad_link(dsrc, recv) == GST_PAD_LINK_OK, "link demux src_0");
    CHECK(gst_element_set_state(demux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(16, 16);
    CHECK(push_preamble(push, caps), "demux preamble");
    GstBuffer *in = make_nvds_batch_buffer(0, 0, 7);
    CHECK(in != NULL, "synthetic batch");
    CHECK(gst_pad_push(push, in) == GST_FLOW_OK, "push batch into demux");
    GstBuffer *out = wait_buf(ctx.q, 2000);
    CHECK(out != NULL, "demux emitted src_0");
    if (out) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
        CHECK(bm != NULL, "demux output has batch meta");
        if (bm) {
            CHECK(bm->num_frames_in_batch == 1, "demux single-frame batch");
            NvDsFrameMeta *fm = nvds_get_nth_frame_meta(bm->frame_meta_list, 0);
            CHECK(fm && fm->source_id == 0, "demux preserved source-id");
            CHECK(fm && fm->frame_num == 7, "demux preserved frame-num");
        }
        gst_buffer_unref(out);
    }
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    if (dsink)
        gst_object_unref(dsink);
    if (dsrc)
        gst_object_unref(dsrc);
    teardown_pads(push, recv, demux);
}

#ifndef MUX_TEST_FIXTURE_DIR
#define MUX_TEST_FIXTURE_DIR "."
#endif

static void test_config_file_yaml_sets_batch_size(void)
{
    GstElement *e = make_mux();
    if (!e)
        return;
    gchar *path = g_build_filename(MUX_TEST_FIXTURE_DIR, "mux_config_batch2.yml", NULL);
    CHECK(g_file_test(path, G_FILE_TEST_IS_REGULAR), "YAML fixture exists");
    g_object_set(e, "config-file-path", path, NULL);
    guint batch = 0;
    gchar *got = NULL;
    g_object_get(e, "batch-size", &batch, "config-file-path", &got, NULL);
    CHECK(batch == 2, "YAML [property] batch-size applied to GObject");
    CHECK(got && strstr(got, "mux_config_batch2.yml") != NULL, "config-file-path stored");
    g_free(got);
    g_free(path);
    gst_object_unref(e);
}

static void test_config_file_ini_sets_batch_size(void)
{
    GstElement *e = make_mux();
    if (!e)
        return;
    gchar *path = g_build_filename(MUX_TEST_FIXTURE_DIR, "mux_config_batch3.txt", NULL);
    CHECK(g_file_test(path, G_FILE_TEST_IS_REGULAR), "INI fixture exists");
    g_object_set(e, "config-file-path", path, NULL);
    guint batch = 0;
    g_object_get(e, "batch-size", &batch, NULL);
    CHECK(batch == 3, "INI [property] batch-size applied to GObject");
    g_free(path);
    gst_object_unref(e);
}

/* Default batch-size is 0 (no batches). File batch-size=2 must form a 2-frame
 * batch without a GObject batch-size set. The fixture also sets
 * max-same-source-frames=1, so the two frames come from two sources. */
static void test_config_file_forms_batch(void)
{
    GstElement *mux = make_mux();
    if (!mux)
        return;
    gchar *path = g_build_filename(MUX_TEST_FIXTURE_DIR, "mux_config_batch2.yml", NULL);
    /* Long timeout so the first frame does not flush as a partial batch. */
    g_object_set(mux, "config-file-path", path, "width", 16, "height", 16, "batched-push-timeout",
                 2000000, NULL);
    g_free(path);
    GstPad *sink = gst_element_request_pad_simple(mux, "sink_0");
    GstPad *sink1 = gst_element_request_pad_simple(mux, "sink_1");
    GstPad *msrc = gst_element_get_static_pad(mux, "src");
    RecvCtx ctx = {.q = g_async_queue_new()};
    GstPad *push = make_push_pad();
    GstPad *push1 = make_push_pad();
    GstPad *recv = make_recv_pad(&ctx);
    CHECK(gst_pad_link(push, sink) == GST_PAD_LINK_OK, "link sink_0");
    CHECK(gst_pad_link(push1, sink1) == GST_PAD_LINK_OK, "link sink_1");
    CHECK(gst_pad_link(msrc, recv) == GST_PAD_LINK_OK, "link src");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "playing");
    GstCaps *caps = nv12_caps(16, 16);
    CHECK(push_preamble(push, caps), "preamble");
    CHECK(push_preamble(push1, caps), "preamble sink_1");
    CHECK(gst_pad_push(push, make_nv12_buffer(16, 16, 16)) == GST_FLOW_OK, "push 0");
    GstBuffer *partial = wait_buf(ctx.q, 50);
    CHECK(partial == NULL, "batch-size=2 does not emit after one frame");
    if (partial)
        gst_buffer_unref(partial);
    CHECK(gst_pad_push(push1, make_nv12_buffer(16, 16, 32)) == GST_FLOW_OK, "push 1");
    GstBuffer *out = wait_buf(ctx.q, 2000);
    CHECK(out != NULL, "config batch-size=2 emitted a batch");
    if (out) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
        CHECK(bm != NULL, "batch meta");
        if (bm)
            CHECK(bm->num_frames_in_batch == 2, "two frames from config batch-size");
        gst_buffer_unref(out);
    }
    gst_caps_unref(caps);
    g_async_queue_unref(ctx.q);
    if (sink)
        gst_object_unref(sink);
    if (sink1)
        gst_object_unref(sink1);
    if (msrc)
        gst_object_unref(msrc);
    gst_pad_set_active(push1, FALSE);
    gst_object_unref(push1);
    teardown_pads(push, recv, mux);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvmultistream_register(NULL), "register nvstreammux+nvstreamdemux");
    test_factory();
    test_properties_exist();
    test_property_defaults();
    test_classic_property_defaults();
    test_request_pads();
    test_batch_size_one_push_pull();
    test_pad_flush_stop_stays_on_its_pad();
    test_nvmm_sink_caps_reach_src();
    test_classic_live_source_pts();
    test_classic_padding_and_memory();
    test_classic_output_surface_reuse();
    test_classic_interpolation_method();
    test_mux_output_maps_as_video();
    test_device_frame_batch_descriptor();
    test_timeout_partial_batch();
    test_demux_splits_batch();
    test_config_file_yaml_sets_batch_size();
    test_config_file_ini_sets_batch_size();
    test_config_file_forms_batch();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvstreammux: all checks passed\n");
    return 0;
}
