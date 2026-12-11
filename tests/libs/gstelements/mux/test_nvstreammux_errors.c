/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvstreammux failure reporting. GstFlowReturn (GStreamer core docs): an
 * element that returns GST_FLOW_ERROR posts the details with
 * GST_ELEMENT_ERROR. A mux whose batching thread stops must therefore put an
 * error on the bus and hand the fatal flow back to its sink pads, instead of
 * leaving the application waiting for an EOS that never comes.
 *
 * Failures are injected with -Wl,--wrap on the HIP and composition entry
 * points. HIP is never reported present when it is not.
 */
#include <stdio.h>
#include <string.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include "gstnvstreammux.h"
#include "mux_blit.h"
#include "mux_hip.h"
#include "nvbufsurface.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

static gboolean g_hide_hip;
static gboolean g_fail_blit;

gboolean __real_gst_nv_mux_hip_available(void);
gboolean __wrap_gst_nv_mux_hip_available(void);
gboolean __wrap_gst_nv_mux_hip_available(void)
{
    return g_hide_hip ? FALSE : __real_gst_nv_mux_hip_available();
}

gboolean __real_gst_nv_mux_blit_frame(const GstVideoFrame *src, NvBufSurface *dst, guint index,
                                      gboolean enable_padding, guint interpolation_method);
gboolean __wrap_gst_nv_mux_blit_frame(const GstVideoFrame *src, NvBufSurface *dst, guint index,
                                      gboolean enable_padding, guint interpolation_method);
gboolean __wrap_gst_nv_mux_blit_frame(const GstVideoFrame *src, NvBufSurface *dst, guint index,
                                      gboolean enable_padding, guint interpolation_method)
{
    if (g_fail_blit)
        return FALSE;
    return __real_gst_nv_mux_blit_frame(src, dst, index, enable_padding, interpolation_method);
}

typedef struct {
    GstFlowReturn reply;
    GAsyncQueue *q;
} RecvCtx;

static GstFlowReturn recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    RecvCtx *ctx = gst_pad_get_element_private(pad);
    (void)parent;
    if (ctx->q)
        g_async_queue_push(ctx->q, gst_buffer_ref(buf));
    gst_buffer_unref(buf);
    return ctx->reply;
}

static gboolean recv_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    (void)pad;
    (void)parent;
    gst_event_unref(event);
    return TRUE;
}

typedef struct {
    GstElement *mux;
    GstBus *bus;
    GstPad *sink;
    GstPad *push;
    GstPad *recv;
    RecvCtx ctx;
} Rig;

static gboolean rig_start(Rig *r, guint compute_hw, GstFlowReturn reply)
{
    memset(r, 0, sizeof(*r));
    r->mux = gst_element_factory_make("nvstreammux", NULL);
    CHECK(r->mux != NULL, "factory nvstreammux");
    if (!r->mux)
        return FALSE;
    r->bus = gst_bus_new();
    gst_element_set_bus(r->mux, r->bus);
    g_object_set(r->mux, "batch-size", 1u, "width", 16u, "height", 16u, "batched-push-timeout",
                 33000, "compute-hw", compute_hw, NULL);
    r->ctx.reply = reply;
    r->ctx.q = g_async_queue_new_full((GDestroyNotify)gst_buffer_unref);
    r->sink = gst_element_request_pad_simple(r->mux, "sink_0");
    GstPad *msrc = gst_element_get_static_pad(r->mux, "src");
    r->push = gst_pad_new("src", GST_PAD_SRC);
    gst_pad_set_active(r->push, TRUE);
    r->recv = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(r->recv, &r->ctx);
    gst_pad_set_chain_function(r->recv, recv_chain);
    gst_pad_set_event_function(r->recv, recv_event);
    gst_pad_set_active(r->recv, TRUE);
    CHECK(gst_pad_link(r->push, r->sink) == GST_PAD_LINK_OK, "link input");
    CHECK(gst_pad_link(msrc, r->recv) == GST_PAD_LINK_OK, "link output");
    gst_object_unref(msrc);
    CHECK(gst_element_set_state(r->mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "mux playing");
    GstCaps *caps =
        gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT, 16,
                            "height", G_TYPE_INT, 16, "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    CHECK(gst_pad_push_event(r->push, gst_event_new_stream_start("mux-errors")), "stream-start");
    CHECK(gst_pad_push_event(r->push, gst_event_new_caps(caps)), "caps");
    CHECK(gst_pad_push_event(r->push, gst_event_new_segment(&seg)), "segment");
    return TRUE;
}

static GstBuffer *nv12(guint64 frame)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, 16, 16);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, 0x50, info.size);
    GST_BUFFER_PTS(buf) = frame * GST_SECOND / 30;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

/* Push frames until the mux hands a non-OK flow back or the bound runs out.
 * Before the fix the second frame blocks forever in the per-pad queue limit,
 * so the pushes run on a helper thread and the test checks it ended. */
typedef struct {
    GstPad *push;
    GstFlowReturn last;
    gint pushed;
} PushJob;

static gpointer push_until_error(gpointer data)
{
    PushJob *job = data;
    job->last = GST_FLOW_OK;
    for (job->pushed = 0; job->pushed < 50 && job->last == GST_FLOW_OK; job->pushed++)
        job->last = gst_pad_push(job->push, nv12((guint64)job->pushed));
    return NULL;
}

static GstMessage *wait_error(GstBus *bus)
{
    return gst_bus_timed_pop_filtered(bus, 5 * GST_SECOND, GST_MESSAGE_ERROR);
}

/* Returns TRUE when the pushing thread finished within 5 s. */
static gboolean run_pushes(PushJob *job)
{
    GThread *t = g_thread_new("mux-errors-push", push_until_error, job);
    gint64 end = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    while (g_get_monotonic_time() < end) {
        if (job->last != GST_FLOW_OK || job->pushed >= 50) {
            g_thread_join(t);
            return TRUE;
        }
        g_usleep(10 * 1000);
    }
    /* Stuck in the chain: leak the thread; the caller fails the check. */
    g_thread_unref(t);
    return FALSE;
}

static void rig_stop(Rig *r, gboolean push_done)
{
    if (!push_done) {
        /* The chain thread is blocked inside the mux. Leave everything alive
         * so the process can still report the failure. */
        return;
    }
    gst_element_set_state(r->mux, GST_STATE_NULL);
    gst_pad_set_active(r->push, FALSE);
    gst_pad_set_active(r->recv, FALSE);
    gst_object_unref(r->push);
    gst_object_unref(r->recv);
    gst_object_unref(r->sink);
    gst_element_set_bus(r->mux, NULL);
    gst_object_unref(r->bus);
    gst_object_unref(r->mux);
    g_async_queue_unref(r->ctx.q);
}

static void check_error(GstMessage *msg, GstElement *mux, GQuark domain, gint code,
                        const char *what)
{
    CHECK(msg != NULL, what);
    if (!msg)
        return;
    GError *err = NULL;
    gchar *dbg = NULL;
    gst_message_parse_error(msg, &err, &dbg);
    CHECK(GST_MESSAGE_SRC(msg) == GST_OBJECT(mux), "error comes from nvstreammux");
    CHECK(err && err->domain == domain, "error domain");
    CHECK(err && err->code == code, "error code");
    g_clear_error(&err);
    g_free(dbg);
    gst_message_unref(msg);
}

/* compute-hw=GPU without HIP: a RESOURCE error on the bus, then
 * GST_FLOW_ERROR back to the source, as for missing hardware in DS. */
static void test_compute_gpu_without_hip(void)
{
    Rig r;
    g_hide_hip = TRUE;
    if (!rig_start(&r, 1u, GST_FLOW_OK))
        return;
    PushJob job = {.push = r.push};
    gboolean done = run_pushes(&job);
    CHECK(done, "compute-hw=GPU without HIP: source push returns instead of blocking");
    CHECK(job.last == GST_FLOW_ERROR, "compute-hw=GPU without HIP: chain returns GST_FLOW_ERROR");
    check_error(wait_error(r.bus), r.mux, GST_RESOURCE_ERROR, GST_RESOURCE_ERROR_NOT_FOUND,
                "compute-hw=GPU without HIP posts an error");
    CHECK(g_async_queue_try_pop(r.ctx.q) == NULL, "no batch leaves the mux");
    CHECK(gst_bus_pop_filtered(r.bus, GST_MESSAGE_ERROR) == NULL, "exactly one error posted");
    g_hide_hip = FALSE;
    rig_stop(&r, done);
}

/* A failed frame composition is a stream error with GST_FLOW_ERROR. */
static void test_composition_failure(void)
{
    Rig r;
    g_hide_hip = TRUE; /* force the host blit even on the GPU host */
    g_fail_blit = TRUE;
    if (!rig_start(&r, 0u, GST_FLOW_OK))
        return;
    PushJob job = {.push = r.push};
    gboolean done = run_pushes(&job);
    CHECK(done, "composition failure: source push returns instead of blocking");
    CHECK(job.last == GST_FLOW_ERROR, "composition failure: chain returns GST_FLOW_ERROR");
    check_error(wait_error(r.bus), r.mux, GST_STREAM_ERROR, GST_STREAM_ERROR_FAILED,
                "composition failure posts an error");
    CHECK(gst_bus_pop_filtered(r.bus, GST_MESSAGE_ERROR) == NULL, "exactly one error posted");
    g_fail_blit = FALSE;
    g_hide_hip = FALSE;
    rig_stop(&r, done);
}

/* Downstream refuses the batch: the loop stops, posts the flow error and
 * hands the same flow back to the source. */
static void test_downstream_not_negotiated(void)
{
    Rig r;
    if (!rig_start(&r, 0u, GST_FLOW_NOT_NEGOTIATED))
        return;
    PushJob job = {.push = r.push};
    gboolean done = run_pushes(&job);
    CHECK(done, "downstream not-negotiated: source push returns instead of blocking");
    CHECK(job.last == GST_FLOW_NOT_NEGOTIATED,
          "downstream not-negotiated: chain returns the downstream flow");
    check_error(wait_error(r.bus), r.mux, GST_STREAM_ERROR, GST_STREAM_ERROR_FAILED,
                "downstream not-negotiated posts a flow error");
    rig_stop(&r, done);
}

/* Downstream EOS is not an error: no message, EOS goes back to the source. */
static void test_downstream_eos(void)
{
    Rig r;
    if (!rig_start(&r, 0u, GST_FLOW_EOS))
        return;
    PushJob job = {.push = r.push};
    gboolean done = run_pushes(&job);
    CHECK(done, "downstream EOS: source push returns instead of blocking");
    CHECK(job.last == GST_FLOW_EOS, "downstream EOS: chain returns GST_FLOW_EOS");
    CHECK(gst_bus_timed_pop_filtered(r.bus, 200 * GST_MSECOND, GST_MESSAGE_ERROR) == NULL,
          "downstream EOS posts no error");
    rig_stop(&r, done);
}

/* After a failure the element restarts cleanly: READY -> PLAYING again
 * produces batches. */
static void test_restart_after_error(void)
{
    Rig r;
    g_hide_hip = TRUE;
    g_fail_blit = TRUE;
    if (!rig_start(&r, 0u, GST_FLOW_OK))
        return;
    PushJob job = {.push = r.push};
    gboolean done = run_pushes(&job);
    CHECK(done && job.last == GST_FLOW_ERROR, "first run fails");
    if (!done) {
        rig_stop(&r, FALSE);
        return;
    }
    g_fail_blit = FALSE;
    gst_element_set_state(r.mux, GST_STATE_READY);
    CHECK(gst_element_set_state(r.mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "restart playing");
    GstCaps *caps =
        gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT, 16,
                            "height", G_TYPE_INT, 16, "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
    GstSegment seg;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    gst_pad_push_event(r.push, gst_event_new_stream_start("mux-errors-2"));
    gst_pad_push_event(r.push, gst_event_new_caps(caps));
    gst_pad_push_event(r.push, gst_event_new_segment(&seg));
    CHECK(gst_pad_push(r.push, nv12(0)) == GST_FLOW_OK, "push after restart");
    GstBuffer *out = g_async_queue_timeout_pop(r.ctx.q, 2 * G_TIME_SPAN_SECOND);
    CHECK(out != NULL, "batch after restart");
    if (out)
        gst_buffer_unref(out);
    g_hide_hip = FALSE;
    rig_stop(&r, TRUE);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvmultistream_register(NULL), "register nvstreammux");
    test_compute_gpu_without_hip();
    test_composition_failure();
    test_downstream_not_negotiated();
    test_downstream_eos();
    test_restart_after_error();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvstreammux_errors: all checks passed\n");
    return 0;
}
