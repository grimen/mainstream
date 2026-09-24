/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * #281 contract tests: nvstreammux adaptive-batching and sync-inputs pacing.
 *
 * Written before the implementation. Expected behaviour comes from the Apache-2.0 fork
 * (read as a contract, not copied):
 *  - utils/nvstreammux/nvstreammux_batch.cpp
 *      get_batch_size():        adaptive-batching -> (sources - EOS sources) per batch
 *      get_config_batch_size(): adaptive-batching -> max(batch-size, sources); it is the
 *                               batch-size property getter and max_frames_in_batch
 *      synchronize_buffers_in_pad(): with sync-inputs an early buffer (and the ones
 *                               queued behind it) stays out of the batch, a late one is
 *                               dropped
 *  - gst-nvmultistream2/gstnvtimesynch.cpp get_synch_info(): running time from the pad
 *    segment; early if rt > now - min_fps_dur; late if rt + upstream latency <
 *    now - min_fps_dur; the pipeline is "starting" (all on time) without a clock
 *  - gst-nvmultistream2/gstnvstreammux.cpp: max-latency adds to the upstream latency;
 *    with sync-inputs a live peer's min latency (+ min_fps_dur) adds too
 *    (gst_nvstreammux_get_latency_unlocked); the NTP timestamp is taken in the chain
 *    function when the frame arrives (system-time mode, attach-sys-ts=1)
 *  - gst-nvmultistream2/gstnvstreammux_pads.cpp GstBatchBufferWrapper::push: with
 *    sync-inputs the batch PTS is the max running time of its frames
 *
 * min_fps_dur is batched-push-timeout here (overall-min-fps pacing is deferred, see
 * PORTING-NOTES). Timing checks use margins of seconds or inequalities that hold
 * however late the mux thread runs; nothing asserts a tight wall-clock bound.
 */
#include <stdio.h>
#include <string.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include "gstnvstreammux.h"
#include "gstnvdsmeta.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#ifndef MUX_TEST_FIXTURE_DIR
#define MUX_TEST_FIXTURE_DIR "."
#endif

#define W 16
#define H 16
#define MAX_IN 4

/* ------------------------------------------------------------ harness */

typedef struct {
    GAsyncQueue *q;
    GMutex lock;
    GCond cond;
    gboolean gate_closed;
    gboolean in_push;
} RecvCtx;

static GstFlowReturn recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    RecvCtx *ctx = gst_pad_get_element_private(pad);
    (void)parent;
    g_mutex_lock(&ctx->lock);
    ctx->in_push = TRUE;
    g_cond_broadcast(&ctx->cond);
    while (ctx->gate_closed)
        g_cond_wait(&ctx->cond, &ctx->lock);
    ctx->in_push = FALSE;
    g_mutex_unlock(&ctx->lock);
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

typedef struct {
    GstElement *mux;
    GstPad *msrc;
    GstPad *recv;
    RecvCtx ctx;
    guint n_in;
    GstPad *sinks[MAX_IN];
    GstPad *push[MAX_IN];
    GstClock *clock;
    GstClockTime upstream_min; /* answered to LATENCY queries if valid (live) */
} Harness;

static gboolean push_query(GstPad *pad, GstObject *parent, GstQuery *query)
{
    Harness *h = gst_pad_get_element_private(pad);
    (void)parent;
    if (GST_QUERY_TYPE(query) == GST_QUERY_LATENCY && GST_CLOCK_TIME_IS_VALID(h->upstream_min)) {
        gst_query_set_latency(query, TRUE, h->upstream_min, GST_CLOCK_TIME_NONE);
        return TRUE;
    }
    return gst_pad_query_default(pad, parent, query);
}

static gchar *fixture(const gchar *name)
{
    return g_build_filename(MUX_TEST_FIXTURE_DIR, name, NULL);
}

static void harness_init(Harness *h)
{
    memset(h, 0, sizeof(*h));
    h->upstream_min = GST_CLOCK_TIME_NONE;
    h->mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h->mux, "width", W, "height", H, NULL);
}

/* Links n_in sink pads, goes to PLAYING and pushes the per-pad preamble.
 * segment_base[i] (may be NULL) sets each pad's segment.base. */
static gboolean harness_start(Harness *h, guint n_in, const GstClockTime *segment_base)
{
    GstCaps *caps;
    gboolean ok = TRUE;
    h->n_in = n_in;
    h->ctx.q = g_async_queue_new();
    g_mutex_init(&h->ctx.lock);
    g_cond_init(&h->ctx.cond);
    h->msrc = gst_element_get_static_pad(h->mux, "src");
    h->recv = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(h->recv, &h->ctx);
    gst_pad_set_chain_function(h->recv, recv_chain);
    gst_pad_set_event_function(h->recv, recv_event);
    gst_pad_set_active(h->recv, TRUE);
    ok &= gst_pad_link(h->msrc, h->recv) == GST_PAD_LINK_OK;
    for (guint i = 0; i < n_in; i++) {
        gchar *name = g_strdup_printf("sink_%u", i);
        h->sinks[i] = gst_element_request_pad_simple(h->mux, name);
        g_free(name);
        h->push[i] = gst_pad_new("src", GST_PAD_SRC);
        gst_pad_set_element_private(h->push[i], h);
        gst_pad_set_query_function(h->push[i], push_query);
        gst_pad_set_active(h->push[i], TRUE);
        ok &= h->sinks[i] && gst_pad_link(h->push[i], h->sinks[i]) == GST_PAD_LINK_OK;
    }
    ok &= gst_element_set_state(h->mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
    caps =
        gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT, W,
                            "height", G_TYPE_INT, H, "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
    for (guint i = 0; i < n_in; i++) {
        GstSegment seg;
        gst_segment_init(&seg, GST_FORMAT_TIME);
        if (segment_base)
            seg.base = segment_base[i];
        ok &= gst_pad_push_event(h->push[i], gst_event_new_stream_start("mux-281"));
        ok &= gst_pad_push_event(h->push[i], gst_event_new_caps(gst_caps_ref(caps)));
        ok &= gst_pad_push_event(h->push[i], gst_event_new_segment(&seg));
    }
    gst_caps_unref(caps);
    return ok;
}

/* Gives the mux the system clock with a base time `ago` in the past, so the
 * current running time is about `ago`. */
static void harness_set_clock(Harness *h, GstClockTime ago)
{
    h->clock = gst_system_clock_obtain();
    gst_element_set_start_time(h->mux, GST_CLOCK_TIME_NONE);
    gst_element_set_clock(h->mux, h->clock);
    gst_element_set_base_time(h->mux, gst_clock_get_time(h->clock) - ago);
}

static GstClockTime running_now(Harness *h)
{
    return gst_clock_get_time(h->clock) - gst_element_get_base_time(h->mux);
}

static void gate_close(RecvCtx *ctx)
{
    g_mutex_lock(&ctx->lock);
    ctx->gate_closed = TRUE;
    g_mutex_unlock(&ctx->lock);
}

static void gate_open(RecvCtx *ctx)
{
    g_mutex_lock(&ctx->lock);
    ctx->gate_closed = FALSE;
    g_cond_broadcast(&ctx->cond);
    g_mutex_unlock(&ctx->lock);
}

static gboolean gate_wait_blocked(RecvCtx *ctx, guint timeout_ms)
{
    gint64 end = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
    gboolean ok = TRUE;
    g_mutex_lock(&ctx->lock);
    while (!ctx->in_push && ok)
        ok = g_cond_wait_until(&ctx->cond, &ctx->lock, end);
    ok = ctx->in_push;
    g_mutex_unlock(&ctx->lock);
    return ok;
}

static void harness_stop(Harness *h)
{
    GstBuffer *b;
    gate_open(&h->ctx);
    gst_element_set_state(h->mux, GST_STATE_NULL);
    for (guint i = 0; i < h->n_in; i++) {
        gst_pad_set_active(h->push[i], FALSE);
        gst_object_unref(h->push[i]);
        if (h->sinks[i])
            gst_object_unref(h->sinks[i]);
    }
    gst_pad_set_active(h->recv, FALSE);
    gst_object_unref(h->recv);
    gst_object_unref(h->msrc);
    while ((b = g_async_queue_try_pop(h->ctx.q)))
        gst_buffer_unref(b);
    g_async_queue_unref(h->ctx.q);
    g_mutex_clear(&h->ctx.lock);
    g_cond_clear(&h->ctx.cond);
    if (h->clock)
        gst_object_unref(h->clock);
    gst_object_unref(h->mux);
}

static gboolean push_pts(Harness *h, guint src, GstClockTime pts)
{
    GstVideoInfo info;
    GstBuffer *buf;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, W, H);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, (guint8)(16 + src), info.size);
    GST_BUFFER_PTS(buf) = pts;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return gst_pad_push(h->push[src], buf) == GST_FLOW_OK;
}

static GstBuffer *pop(Harness *h, guint timeout_ms)
{
    return g_async_queue_timeout_pop(h->ctx.q, (guint64)timeout_ms * 1000);
}

static NvDsFrameMeta *frame_of(GstBuffer *b, guint idx)
{
    NvDsBatchMeta *bm = b ? gst_buffer_get_nvds_batch_meta(b) : NULL;
    NvDsMetaList *l = bm ? g_list_nth(bm->frame_meta_list, idx) : NULL;
    return l ? l->data : NULL;
}

static guint frames_in(GstBuffer *b)
{
    NvDsBatchMeta *bm = b ? gst_buffer_get_nvds_batch_meta(b) : NULL;
    return bm ? bm->num_frames_in_batch : 0;
}

/* ------------------------------------------------------------ adaptive-batching */

/* adaptive-batching=1, config batch-size 4, two sources: one frame from each
 * completes the batch (batch = sources), long before batched-push-timeout. */
static void test_adaptive_batch_is_number_of_sources(void)
{
    Harness h;
    gchar *path = fixture("mux_config_adaptive4.yml");
    harness_init(&h);
    g_object_set(h.mux, "config-file-path", path, "batched-push-timeout", 4000000, NULL);
    g_free(path);
    CHECK(harness_start(&h, 2, NULL), "start");
    CHECK(push_pts(&h, 0, 0), "push sink_0");
    CHECK(push_pts(&h, 1, 0), "push sink_1");
    GstBuffer *out = pop(&h, 2000);
    CHECK(out != NULL, "adaptive: 2 sources fill the batch without waiting the 4 s timeout");
    CHECK(frames_in(out) == 2, "adaptive: batch of 2 (sources), not batch-size 4");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* adaptive-batching: an EOS source leaves the batch size, so the remaining
 * source alone completes a batch. */
static void test_adaptive_batch_shrinks_on_eos(void)
{
    Harness h;
    gchar *path = fixture("mux_config_adaptive4.yml");
    harness_init(&h);
    g_object_set(h.mux, "config-file-path", path, "batched-push-timeout", 4000000, NULL);
    g_free(path);
    CHECK(harness_start(&h, 2, NULL), "start");
    CHECK(gst_pad_push_event(h.push[1], gst_event_new_eos()), "EOS sink_1");
    CHECK(push_pts(&h, 0, 0), "push sink_0");
    GstBuffer *out = pop(&h, 2000);
    CHECK(out != NULL, "adaptive: 1 live source + 1 EOS source -> batch of 1 without timeout");
    CHECK(frames_in(out) == 1, "adaptive: batch of 1");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* adaptive-batching: the batch-size property reads max(batch-size, sources)
 * (get_config_batch_size) and so does max_frames_in_batch. */
static void test_adaptive_config_batch_size(void)
{
    Harness h;
    guint bs = 0;
    gchar *path = fixture("mux_config_batch2.yml"); /* batch-size 2, adaptive 1 */
    harness_init(&h);
    g_object_set(h.mux, "config-file-path", path, "batched-push-timeout", 4000000, NULL);
    g_free(path);
    CHECK(harness_start(&h, 3, NULL), "start");
    g_object_get(h.mux, "batch-size", &bs, NULL);
    CHECK(bs == 3, "adaptive: batch-size reads max(batch-size 2, 3 sources) = 3");
    for (guint i = 0; i < 3; i++)
        CHECK(push_pts(&h, i, 0), "push");
    GstBuffer *out = pop(&h, 2000);
    NvDsBatchMeta *bm = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
    CHECK(frames_in(out) == 3, "adaptive: one batch of the 3 sources");
    CHECK(bm && bm->max_frames_in_batch == 3, "max_frames_in_batch = config batch size (3)");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* adaptive-batching=0: batch-size 4 stays the batch size, so one frame from
 * each of two sources does not form a batch before the timeout. */
static void test_adaptive_off_keeps_batch_size(void)
{
    Harness h;
    guint bs = 0;
    gchar *path = fixture("mux_config_cap2.yml"); /* batch-size 4, adaptive 0 */
    harness_init(&h);
    g_object_set(h.mux, "config-file-path", path, "batched-push-timeout", 4000000, NULL);
    g_free(path);
    CHECK(harness_start(&h, 2, NULL), "start");
    g_object_get(h.mux, "batch-size", &bs, NULL);
    CHECK(bs == 4, "adaptive off: batch-size reads 4");
    CHECK(push_pts(&h, 0, 0), "push sink_0");
    CHECK(push_pts(&h, 1, 0), "push sink_1");
    GstBuffer *out = pop(&h, 300);
    CHECK(out == NULL, "adaptive off: 2 of 4 frames do not form a batch");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* ------------------------------------------------------------ sync-inputs */

/* Running time now ~= 10 s, max-latency 5 s. A frame 8 s behind is late (dropped);
 * one 1 s behind is on time (batched). The dropped frame does not count in
 * frame_num. */
static void test_sync_inputs_drops_late_frame(void)
{
    Harness h;
    harness_init(&h);
    g_object_set(h.mux, "batch-size", 1, "sync-inputs", TRUE, "max-latency",
                 (guint64)(5 * GST_SECOND), NULL);
    harness_set_clock(&h, 10 * GST_SECOND);
    CHECK(harness_start(&h, 1, NULL), "start");
    GstClockTime late = running_now(&h) - 8 * GST_SECOND;
    GstClockTime ontime = running_now(&h) - 1 * GST_SECOND;
    CHECK(push_pts(&h, 0, late), "push late frame");
    CHECK(push_pts(&h, 0, ontime), "push on-time frame");
    GstBuffer *out = pop(&h, 3000);
    NvDsFrameMeta *fm = frame_of(out, 0);
    CHECK(fm != NULL, "a batch is formed");
    CHECK(fm && fm->buf_pts == ontime, "sync-inputs: the late frame is dropped");
    CHECK(fm && fm->frame_num == 0, "the dropped frame does not advance frame_num");
    if (out)
        gst_buffer_unref(out);
    out = pop(&h, 300);
    CHECK(out == NULL, "sync-inputs: the late frame is never batched");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* Without sync-inputs the same late frame is batched (no pacing). */
static void test_no_sync_inputs_keeps_late_frame(void)
{
    Harness h;
    harness_init(&h);
    g_object_set(h.mux, "batch-size", 1, NULL);
    harness_set_clock(&h, 10 * GST_SECOND);
    CHECK(harness_start(&h, 1, NULL), "start");
    CHECK(push_pts(&h, 0, 0), "push late frame");
    GstBuffer *out = pop(&h, 3000);
    CHECK(frames_in(out) == 1, "sync-inputs off: late frame still batched");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* An early frame (running time 1.5 s ahead) on sink_0 stays out of the batch;
 * the on-time frame of sink_1 goes out alone after batched-push-timeout. The
 * early frame follows once its running time is reached: when it arrives, the
 * clock is past its running time. */
static void test_sync_inputs_holds_early_frame(void)
{
    Harness h;
    harness_init(&h);
    g_object_set(h.mux, "batch-size", 2, "sync-inputs", TRUE, "batched-push-timeout", 40000,
                 "max-latency", (guint64)(5 * GST_SECOND), NULL);
    harness_set_clock(&h, 10 * GST_SECOND);
    CHECK(harness_start(&h, 2, NULL), "start");
    GstClockTime early = running_now(&h) + 1500 * GST_MSECOND;
    GstClockTime ontime = running_now(&h) - 1 * GST_SECOND;
    CHECK(push_pts(&h, 0, early), "push early frame sink_0");
    CHECK(push_pts(&h, 1, ontime), "push on-time frame sink_1");
    GstBuffer *first = pop(&h, 3000);
    NvDsFrameMeta *fm = frame_of(first, 0);
    CHECK(frames_in(first) == 1, "sync-inputs: the early frame is not in the first batch");
    CHECK(fm && fm->source_id == 1 && fm->buf_pts == ontime, "first batch = on-time sink_1");
    if (first)
        gst_buffer_unref(first);
    GstBuffer *second = pop(&h, 10000);
    GstClockTime at = running_now(&h);
    fm = frame_of(second, 0);
    CHECK(fm && fm->source_id == 0 && fm->buf_pts == early, "the early frame follows later");
    CHECK(second == NULL || at >= early, "the early frame is not batched before its time");
    if (second)
        gst_buffer_unref(second);
    harness_stop(&h);
}

/* No clock (standalone element): the pipeline is "starting", every frame is on
 * time. With sync-inputs the batch PTS is the max running time of its frames:
 * sink_1's segment.base = 7 s, so PTS 2 s there is running time 9 s. */
static void test_sync_inputs_batch_pts_is_max_running_time(void)
{
    Harness h;
    const GstClockTime base[2] = {0, 7 * GST_SECOND};
    harness_init(&h);
    g_object_set(h.mux, "batch-size", 2, "sync-inputs", TRUE, "batched-push-timeout", 4000000,
                 NULL);
    CHECK(harness_start(&h, 2, base), "start");
    CHECK(push_pts(&h, 0, 1 * GST_SECOND), "push sink_0 (rt 1 s)");
    CHECK(push_pts(&h, 1, 2 * GST_SECOND), "push sink_1 (rt 9 s)");
    GstBuffer *out = pop(&h, 3000);
    CHECK(frames_in(out) == 2, "no clock: both frames on time");
    CHECK(out && GST_BUFFER_PTS(out) == 9 * GST_SECOND,
          "sync-inputs: batch PTS = max running time of its frames");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* sync-inputs + live upstream reporting 5 s min latency (max-latency 0): a
 * frame 1 s behind is inside the upstream latency, so it is batched. */
static void test_sync_inputs_uses_live_peer_latency(void)
{
    Harness h;
    harness_init(&h);
    g_object_set(h.mux, "batch-size", 1, "sync-inputs", TRUE, NULL);
    h.upstream_min = 5 * GST_SECOND;
    harness_set_clock(&h, 10 * GST_SECOND);
    CHECK(harness_start(&h, 1, NULL), "start");
    GstClockTime pts = running_now(&h) - 1 * GST_SECOND;
    CHECK(push_pts(&h, 0, pts), "push");
    GstBuffer *out = pop(&h, 3000);
    NvDsFrameMeta *fm = frame_of(out, 0);
    CHECK(fm && fm->buf_pts == pts, "live peer latency widens the on-time window");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* Same without upstream latency: 1 s behind is late and dropped. */
static void test_sync_inputs_no_latency_drops(void)
{
    Harness h;
    harness_init(&h);
    g_object_set(h.mux, "batch-size", 1, "sync-inputs", TRUE, NULL);
    harness_set_clock(&h, 10 * GST_SECOND);
    CHECK(harness_start(&h, 1, NULL), "start");
    CHECK(push_pts(&h, 0, running_now(&h) - 1 * GST_SECOND), "push");
    GstBuffer *out = pop(&h, 500);
    CHECK(out == NULL, "no upstream latency: a frame 1 s behind is late and dropped");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* ------------------------------------------------------------ NTP stamp */

/* attach-sys-ts: ntp_timestamp is the system time when the frame reached the
 * mux (chain), not when its batch was formed. Hold the mux thread downstream,
 * queue a frame, wait, release: the frame's NTP is not after its push returned. */
static void test_ntp_timestamp_taken_on_arrival(void)
{
    Harness h;
    harness_init(&h);
    g_object_set(h.mux, "batch-size", 1, "attach-sys-ts", TRUE, NULL);
    CHECK(harness_start(&h, 1, NULL), "start");
    gate_close(&h.ctx);
    CHECK(push_pts(&h, 0, 0), "push warm-up frame");
    CHECK(gate_wait_blocked(&h.ctx, 3000), "mux thread parked downstream");
    CHECK(push_pts(&h, 0, GST_SECOND / 30), "push frame");
    guint64 pushed_ns = (guint64)g_get_real_time() * 1000;
    g_usleep(300 * 1000);
    gate_open(&h.ctx);
    GstBuffer *first = pop(&h, 3000);
    GstBuffer *second = pop(&h, 3000);
    NvDsFrameMeta *fm = frame_of(second, 0);
    CHECK(fm != NULL, "second batch delivered");
    CHECK(fm && fm->ntp_timestamp > 0 && fm->ntp_timestamp <= pushed_ns,
          "ntp_timestamp = arrival time, not batch time");
    if (first)
        gst_buffer_unref(first);
    if (second)
        gst_buffer_unref(second);
    harness_stop(&h);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvmultistream_register(NULL), "register nvstreammux");
    test_adaptive_batch_is_number_of_sources();
    test_adaptive_batch_shrinks_on_eos();
    test_adaptive_config_batch_size();
    test_adaptive_off_keeps_batch_size();
    test_sync_inputs_drops_late_frame();
    test_no_sync_inputs_keeps_late_frame();
    test_sync_inputs_holds_early_frame();
    test_sync_inputs_batch_pts_is_max_running_time();
    test_sync_inputs_uses_live_peer_latency();
    test_sync_inputs_no_latency_drops();
    test_ntp_timestamp_taken_on_arrival();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvstreammux_adaptive_sync: all checks passed\n");
    return 0;
}
