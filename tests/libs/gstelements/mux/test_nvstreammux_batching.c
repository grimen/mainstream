/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract tests: nvstreammux applies the batching keys of config-file-path
 *. Derived from the DS 9.1 new-nvstreammux public docs (mux config
 * file table) and the Apache-2.0 fork (utils/nvstreammux/nvstreammux_batch.cpp
 * BatchPolicy::form_batch / update_with_source, gstnvstreammux.cpp
 * configure_module):
 *  - batch-size in the file overrides the plugin property, whatever the
 *    order the two are set in; without it the plugin property wins.
 *  - max-same-source-frames: max number of any stream's frames per batch.
 *  - algorithm-type 1: round-robin across sources of equal priority.
 *  - algorithm-type 2 / priority: higher-priority (lower value) sources are
 *    batched first.
 * All GObject-level, so these build and run against the earlier element.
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
#define MAX_IN 16

/* Downstream sink that can hold the mux streaming thread inside
 * gst_pad_push() so the test can queue input deterministically. */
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

/* Wait until the mux thread is parked in the closed gate. */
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

typedef struct {
    GstElement *mux;
    GstPad *msrc;
    GstPad *recv;
    RecvCtx ctx;
    guint n_in;
    GstPad *sinks[MAX_IN];
    GstPad *push[MAX_IN];
} Harness;

static gchar *fixture(const gchar *name)
{
    return g_build_filename(MUX_TEST_FIXTURE_DIR, name, NULL);
}

static GstBuffer *make_nv12_buffer(guint8 yval)
{
    GstVideoInfo info;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, W, H);
    GstBuffer *buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, yval, info.size);
    GST_BUFFER_PTS(buf) = 0;
    GST_BUFFER_DURATION(buf) = GST_SECOND / 30;
    return buf;
}

/* Build mux with n_in sink pads named sink_<ids[i]>. Properties are applied
 * by the caller before this runs. Goes to PLAYING and pushes the stream
 * preamble. */
static gboolean harness_start_pads(Harness *h, const guint *ids, guint n_in)
{
    GstCaps *caps;
    GstSegment seg;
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
        gchar *name = g_strdup_printf("sink_%u", ids[i]);
        h->sinks[i] = gst_element_request_pad_simple(h->mux, name);
        g_free(name);
        h->push[i] = gst_pad_new("src", GST_PAD_SRC);
        gst_pad_set_active(h->push[i], TRUE);
        ok &= h->sinks[i] && gst_pad_link(h->push[i], h->sinks[i]) == GST_PAD_LINK_OK;
    }
    ok &= gst_element_set_state(h->mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
    caps =
        gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT, W,
                            "height", G_TYPE_INT, H, "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
    gst_segment_init(&seg, GST_FORMAT_TIME);
    for (guint i = 0; i < n_in; i++) {
        ok &= gst_pad_push_event(h->push[i], gst_event_new_stream_start("mux-334"));
        ok &= gst_pad_push_event(h->push[i], gst_event_new_caps(gst_caps_ref(caps)));
        ok &= gst_pad_push_event(h->push[i], gst_event_new_segment(&seg));
    }
    gst_caps_unref(caps);
    return ok;
}

static gboolean harness_start(Harness *h, guint n_in)
{
    guint ids[MAX_IN];
    for (guint i = 0; i < n_in && i < MAX_IN; i++)
        ids[i] = i;
    return harness_start_pads(h, ids, n_in);
}

static void harness_clear(Harness *h)
{
    GstBuffer *b;
    gate_open(&h->ctx);
    gst_element_set_state(h->mux, GST_STATE_NULL);
    for (guint i = 0; i < h->n_in; i++) {
        gst_pad_set_active(h->push[i], FALSE);
        gst_object_unref(h->push[i]);
        if (h->sinks[i])
            gst_element_release_request_pad(h->mux, h->sinks[i]);
    }
    gst_pad_set_active(h->recv, FALSE);
    gst_object_unref(h->recv);
    gst_object_unref(h->msrc);
    while ((b = g_async_queue_try_pop(h->ctx.q)))
        gst_buffer_unref(b);
    g_async_queue_unref(h->ctx.q);
    g_mutex_clear(&h->ctx.lock);
    g_cond_clear(&h->ctx.cond);
}

static void harness_stop(Harness *h)
{
    harness_clear(h);
    gst_object_unref(h->mux);
}

static gboolean push_frame(Harness *h, guint src)
{
    return gst_pad_push(h->push[src], make_nv12_buffer((guint8)(16 + src))) == GST_FLOW_OK;
}

/* Per-source frame counts of one batch; returns frames in batch (-1: none). */
static gint batch_counts(GstBuffer *out, guint counts[MAX_IN], gint frame_nums[MAX_IN][MAX_IN])
{
    NvDsBatchMeta *bm;
    guint seen[MAX_IN] = {0};
    memset(counts, 0, sizeof(guint) * MAX_IN);
    if (!out)
        return -1;
    bm = gst_buffer_get_nvds_batch_meta(out);
    if (!bm)
        return -1;
    for (NvDsMetaList *l = bm->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *fm = l->data;
        if (fm->source_id < MAX_IN) {
            if (frame_nums && seen[fm->source_id] < MAX_IN)
                frame_nums[fm->source_id][seen[fm->source_id]++] = fm->frame_num;
            counts[fm->source_id]++;
        }
    }
    return (gint)bm->num_frames_in_batch;
}

/* File batch-size overrides the plugin property even when the property is set
 * after config-file-path (configure_module runs before the first batch). */
static void test_file_batch_size_wins_over_later_property(void)
{
    Harness h;
    guint bs = 0;
    gchar *path = fixture("mux_config_batch2.yml");
    memset(&h, 0, sizeof(h));
    h.mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h.mux, "config-file-path", path, NULL);
    g_object_set(h.mux, "batch-size", 4, "width", W, "height", H, NULL);
    g_free(path);
    CHECK(harness_start(&h, 1), "start");
    g_object_get(h.mux, "batch-size", &bs, NULL);
    CHECK(bs == 2, "file batch-size=2 wins over batch-size=4 set after config-file-path");
    harness_stop(&h);
}

/* File without batch-size: the plugin property wins, in either order. */
static void test_property_batch_size_without_file_key(void)
{
    for (int order = 0; order < 2; order++) {
        Harness h;
        guint bs = 0;
        gchar *path = fixture("mux_config_no_batch.yml");
        memset(&h, 0, sizeof(h));
        h.mux = gst_element_factory_make("nvstreammux", NULL);
        if (order == 0)
            g_object_set(h.mux, "batch-size", 3, "config-file-path", path, NULL);
        else
            g_object_set(h.mux, "config-file-path", path, "batch-size", 3, NULL);
        g_object_set(h.mux, "width", W, "height", H, NULL);
        g_free(path);
        CHECK(harness_start(&h, 1), "start");
        g_object_get(h.mux, "batch-size", &bs, NULL);
        CHECK(bs == 3, "no batch-size key: plugin batch-size=3 kept");
        harness_stop(&h);
    }
}

/* max-same-source-frames=2, batch-size=4, two sources. Four frames of
 * sink_0 must not fill the batch: it completes with 2 + 2 once sink_1 has
 * two frames. */
static void test_max_same_source_frames_two_sources(void)
{
    Harness h;
    guint c[MAX_IN];
    gchar *path = fixture("mux_config_cap2.yml");
    memset(&h, 0, sizeof(h));
    h.mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h.mux, "config-file-path", path, "width", W, "height", H, "batched-push-timeout",
                 3000000, NULL);
    g_free(path);
    CHECK(harness_start(&h, 2), "start");
    for (int i = 0; i < 4; i++)
        CHECK(push_frame(&h, 0), "push sink_0");
    GstBuffer *early = g_async_queue_timeout_pop(h.ctx.q, 150 * 1000);
    CHECK(early == NULL, "4 frames of one source do not form a batch (cap 2)");
    if (early)
        gst_buffer_unref(early);
    CHECK(push_frame(&h, 1), "push sink_1");
    CHECK(push_frame(&h, 1), "push sink_1");
    GstBuffer *out = early ? NULL : g_async_queue_timeout_pop(h.ctx.q, 2000 * 1000);
    gint n = batch_counts(out, c, NULL);
    CHECK(n == 4, "full batch of 4");
    CHECK(c[0] == 2 && c[1] == 2, "2 frames from each source");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* One source, batch-size 4, cap 2: every batch carries at most 2 frames of
 * it, and frames keep their order. */
static void test_max_same_source_frames_one_source(void)
{
    Harness h;
    guint c[MAX_IN];
    gint fn[MAX_IN][MAX_IN];
    gint total = 0, next = 0;
    gboolean ordered = TRUE;
    gchar *path = fixture("mux_config_cap2.yml");
    memset(&h, 0, sizeof(h));
    h.mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h.mux, "config-file-path", path, "width", W, "height", H, "batched-push-timeout",
                 40000, NULL);
    g_free(path);
    CHECK(harness_start(&h, 1), "start");
    for (int i = 0; i < 4; i++)
        CHECK(push_frame(&h, 0), "push sink_0");
    while (total < 4) {
        GstBuffer *out = g_async_queue_timeout_pop(h.ctx.q, 2000 * 1000);
        gint n = batch_counts(out, c, fn);
        if (n <= 0) {
            CHECK(0, "batches for all 4 frames");
            break;
        }
        CHECK(c[0] <= 2, "at most max-same-source-frames=2 frames of sink_0 per batch");
        for (guint k = 0; k < c[0] && k < MAX_IN; k++)
            if (fn[0][k] != next++)
                ordered = FALSE;
        total += n;
        gst_buffer_unref(out);
    }
    CHECK(total == 4, "all 4 frames delivered");
    CHECK(ordered, "frame_num order kept across batches");
    harness_stop(&h);
}

/* Hold the mux thread in downstream with a first batch, then queue the
 * frames of `order` and release. Returns the next batch. */
static GstBuffer *batch_after_backlog(Harness *h, const guint *order, guint n_order,
                                      const guint *warm, guint n_warm)
{
    gate_close(&h->ctx);
    for (guint i = 0; i < n_warm; i++)
        CHECK(push_frame(h, warm[i]), "push warm-up frame");
    CHECK(gate_wait_blocked(&h->ctx, 2000), "first batch parked downstream");
    for (guint i = 0; i < n_order; i++)
        CHECK(push_frame(h, order[i]), "push backlog frame");
    gate_open(&h->ctx);
    GstBuffer *first = g_async_queue_timeout_pop(h->ctx.q, 2000 * 1000);
    CHECK(first != NULL, "warm-up batch delivered");
    if (first)
        gst_buffer_unref(first);
    return g_async_queue_timeout_pop(h->ctx.q, 2000 * 1000);
}

/* algorithm-type 2: source-config-2 has priority 0, sources 0/1 priority 1.
 * With frames waiting on all three and batch-size 2, sink_2 is batched. */
static void test_priority_source_batched_first(void)
{
    Harness h;
    guint c[MAX_IN];
    const guint warm[] = {0, 1};
    const guint backlog[] = {0, 1, 2};
    gchar *path = fixture("mux_config_priority.yml");
    memset(&h, 0, sizeof(h));
    h.mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h.mux, "config-file-path", path, "width", W, "height", H, "batched-push-timeout",
                 3000000, NULL);
    g_free(path);
    CHECK(harness_start(&h, 3), "start");
    GstBuffer *out = batch_after_backlog(&h, backlog, 3, warm, 2);
    gint n = batch_counts(out, c, NULL);
    CHECK(n == 2, "full batch of 2");
    CHECK(c[2] == 1, "priority-0 source-config-2 is in the batch");
    CHECK(c[0] + c[1] == 1, "one priority-1 source fills the rest");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* algorithm-type 1, equal priorities: after a batch of {0, 1}, the next
 * batch starts at the source that was not served (sink_2), even though
 * sink_0 has the oldest queued frames. */
static void test_round_robin_serves_skipped_source(void)
{
    Harness h;
    guint c[MAX_IN];
    const guint warm[] = {0, 1};
    const guint backlog[] = {0, 0, 1, 1, 2, 2};
    gchar *path = fixture("mux_config_rr.yml");
    memset(&h, 0, sizeof(h));
    h.mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h.mux, "config-file-path", path, "width", W, "height", H, "batched-push-timeout",
                 3000000, NULL);
    g_free(path);
    CHECK(harness_start(&h, 3), "start");
    GstBuffer *out = batch_after_backlog(&h, backlog, 6, warm, 2);
    gint n = batch_counts(out, c, NULL);
    CHECK(n == 2, "full batch of 2");
    CHECK(c[2] == 1, "round-robin: sink_2 served in the next batch");
    CHECK(c[0] <= 1 && c[1] <= 1 && c[2] <= 1, "max-same-source-frames=1 per batch");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* Without config-file-path the v1 FIFO policy is unchanged: batch-size frames
 * of one source still form one batch. */
static void test_no_config_file_keeps_fifo(void)
{
    Harness h;
    guint c[MAX_IN];
    memset(&h, 0, sizeof(h));
    h.mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h.mux, "batch-size", 2, "width", W, "height", H, "batched-push-timeout", 3000000,
                 NULL);
    CHECK(harness_start(&h, 1), "start");
    CHECK(push_frame(&h, 0), "push");
    CHECK(push_frame(&h, 0), "push");
    GstBuffer *out = g_async_queue_timeout_pop(h.ctx.q, 2000 * 1000);
    gint n = batch_counts(out, c, NULL);
    CHECK(n == 2 && c[0] == 2, "no config file: 2 frames of sink_0 in one batch");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* DS nvstreammux: "The muxer pushes the batch downstream when the batch is
 * filled or the batch formation timeout batched-push-timeout is reached",
 * and "The timeout starts running when the first buffer for a new batch is
 * collected" (DS_plugin_gst-nvstreammux). batch-size is the number of frames
 * per batch and the element never lowers it (DECISION-N16-B16-ACTIVE-SET.md).
 * So the first 16 frames of 16 sources, inside the timeout, leave as one
 * 16-frame batch with max_frames_in_batch 16; no startup batch goes early. */
static void test_sixteen_sources_fill_one_batch_of_sixteen(void)
{
    Harness h;
    guint c[MAX_IN];
    memset(&h, 0, sizeof(h));
    h.mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h.mux, "batch-size", 16, "width", W, "height", H, "batched-push-timeout", 3000000,
                 NULL);
    CHECK(harness_start(&h, 16), "start 16 sources");
    for (guint round = 0; round < 2; round++) {
        for (guint s = 0; s < 16; s++) {
            CHECK(push_frame(&h, s), "push one frame per source");
            if (s < 15) {
                GstBuffer *early = g_async_queue_timeout_pop(h.ctx.q, 20 * 1000);
                CHECK(early == NULL, "no batch before batch-size frames or the timeout");
                if (early)
                    gst_buffer_unref(early);
            }
        }
        GstBuffer *out = g_async_queue_timeout_pop(h.ctx.q, 2000 * 1000);
        gint n = batch_counts(out, c, NULL);
        CHECK(n == 16, "one batch carries all 16 frames");
        for (guint s = 0; s < 16; s++)
            CHECK(c[s] == 1, "each source once in the batch");
        NvDsBatchMeta *bm = out ? gst_buffer_get_nvds_batch_meta(out) : NULL;
        CHECK(bm && bm->max_frames_in_batch == 16, "max_frames_in_batch is the batch-size");
        if (out)
            gst_buffer_unref(out);
    }
    guint bs = 0;
    g_object_get(h.mux, "batch-size", &bs, NULL);
    CHECK(bs == 16, "batch-size property stays 16");
    harness_stop(&h);
}

/* DS round-robin: "It tries to collect an average of (batch-size/num-source)
 * frames per batch from each source". Two producers and batch-size 4: the
 * batch waits for four frames, then holds two of each source. One frame
 * each stays queued until batched-push-timeout. */
static void test_round_robin_fills_batch_from_fewer_sources(void)
{
    Harness h;
    guint c[MAX_IN];
    memset(&h, 0, sizeof(h));
    h.mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h.mux, "batch-size", 4, "width", W, "height", H, "batched-push-timeout", 300000,
                 NULL);
    CHECK(harness_start(&h, 2), "start 2 sources");
    gint64 t0 = g_get_monotonic_time();
    CHECK(push_frame(&h, 0) && push_frame(&h, 1), "one frame per source");
    GstBuffer *out = g_async_queue_timeout_pop(h.ctx.q, 2000 * 1000);
    gint64 waited = g_get_monotonic_time() - t0;
    gint n = batch_counts(out, c, NULL);
    CHECK(n == 2 && c[0] == 1 && c[1] == 1, "timeout releases the partial batch");
    CHECK(waited >= 250000, "partial batch waits for batched-push-timeout");
    if (out)
        gst_buffer_unref(out);
    for (guint f = 0; f < 2; f++)
        CHECK(push_frame(&h, 0) && push_frame(&h, 1), "two frames per source");
    out = g_async_queue_timeout_pop(h.ctx.q, 200 * 1000);
    n = batch_counts(out, c, NULL);
    CHECK(n == 4 && c[0] == 2 && c[1] == 2, "full batch takes two frames of each source");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* Batch-size 4 over four sources caps each source at one frame: three frames
 * queued from source 0 do not fill the batch, and it leaves once every
 * source has one, without waiting for batched-push-timeout. */
static void test_source_ahead_does_not_fill_the_batch(void)
{
    Harness h;
    guint c[MAX_IN];
    memset(&h, 0, sizeof(h));
    h.mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h.mux, "batch-size", 4, "width", W, "height", H, "batched-push-timeout", 3000000,
                 NULL);
    CHECK(harness_start(&h, 4), "start 4 sources");
    for (guint f = 0; f < 3; f++)
        CHECK(push_frame(&h, 0), "source 0 runs ahead");
    CHECK(push_frame(&h, 1) && push_frame(&h, 2), "sources 1 and 2 deliver");
    GstBuffer *early = g_async_queue_timeout_pop(h.ctx.q, 50 * 1000);
    CHECK(early == NULL, "no batch while source 3 has nothing queued");
    if (early)
        gst_buffer_unref(early);
    CHECK(push_frame(&h, 3), "source 3 delivers");
    GstBuffer *out = g_async_queue_timeout_pop(h.ctx.q, 1000 * 1000);
    gint n = batch_counts(out, c, NULL);
    CHECK(n == 4 && c[0] == 1 && c[1] == 1 && c[2] == 1 && c[3] == 1, "one frame from each source");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&h);
}

/* Park one FIFO batch, then queue `n` frames of each pad as a clump.
 * `push_idx` indexes the harness pads; `source_ids` are the mux source ids
 * those pads must contribute, one frame each, to every following batch. */
static void expect_balanced_batches(Harness *h, const guint *push_idx, const guint *source_ids,
                                    guint n_sources, guint n, const guint *warm, guint n_warm)
{
    guint backlog_n = n * n_sources;
    guint *backlog = g_new(guint, backlog_n);
    guint k = 0;
    for (guint s = 0; s < n_sources; s++)
        for (guint f = 0; f < n; f++)
            backlog[k++] = push_idx[s];
    GstBuffer *first = batch_after_backlog(h, backlog, backlog_n, warm, n_warm);
    g_free(backlog);
    for (guint b = 0; b < n; b++) {
        guint c[MAX_IN];
        GstBuffer *out = b == 0 ? first : g_async_queue_timeout_pop(h->ctx.q, 2000 * 1000);
        gint got = batch_counts(out, c, NULL);
        gboolean ok = got == (gint)n_sources;
        for (guint s = 0; ok && s < n_sources; s++)
            ok = c[source_ids[s]] == 1;
        if (!ok)
            fprintf(stderr, "  balanced batch %u: n=%d\n", b, got);
        CHECK(ok, "no config file: one frame from each queued source");
        if (out)
            gst_buffer_unref(out);
    }
}

/* Three sources each queue a clump before the mux can emit. FIFO would put
 * three frames of sink_0 in the first batch; the no-config path takes one
 * from each pad. */
static void test_no_config_file_balances_queued_sources(void)
{
    Harness h;
    const guint warm[] = {0, 0, 0};
    const guint idx[] = {0, 1, 2};
    memset(&h, 0, sizeof(h));
    h.mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h.mux, "batch-size", 3, "width", W, "height", H, "batched-push-timeout", 3000000,
                 NULL);
    CHECK(harness_start(&h, 3), "start");
    expect_balanced_batches(&h, idx, idx, 3, 3, warm, 3);
    harness_stop(&h);
}

/* Branch-mux shape: sink_1/2/3 and no sink_0. Clumps of sink_1, then sink_2,
 * then sink_3 must still come out as one frame of sources 1, 2 and 3. */
static void test_no_config_file_balances_gap_pads(void)
{
    Harness h;
    const guint ids[] = {1, 2, 3};
    const guint warm[] = {0, 0, 0};
    const guint push_idx[] = {0, 1, 2};
    memset(&h, 0, sizeof(h));
    h.mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h.mux, "batch-size", 3, "width", W, "height", H, "batched-push-timeout", 3000000,
                 NULL);
    CHECK(harness_start_pads(&h, ids, 3), "start");
    expect_balanced_batches(&h, push_idx, ids, 3, 3, warm, 3);
    harness_stop(&h);
}

static void test_no_config_rotates_when_sources_exceed_batch(void)
{
    Harness h;
    const guint expected[3][2] = {{0, 1}, {2, 0}, {1, 2}};
    memset(&h, 0, sizeof(h));
    h.mux = gst_element_factory_make("nvstreammux", NULL);
    g_object_set(h.mux, "batch-size", 2, "width", W, "height", H, "batched-push-timeout", 3000000,
                 NULL);
    CHECK(harness_start(&h, 3), "start rotating sources");
    for (guint batch = 0; batch < 3; batch++) {
        gate_close(&h.ctx);
        for (guint src = 0; src < 3; src++)
            CHECK(push_frame(&h, src), "queue continuously ready source");
        CHECK(gate_wait_blocked(&h.ctx, 2000), "wait for rotating batch");
        gate_open(&h.ctx);
        GstBuffer *out = g_async_queue_timeout_pop(h.ctx.q, 2000 * 1000);
        guint counts[MAX_IN];
        CHECK(batch_counts(out, counts, NULL) == 2, "full rotating batch");
        CHECK(counts[expected[batch][0]] == 1 && counts[expected[batch][1]] == 1,
              "batch rotates past previously served sources");
        if (out)
            gst_buffer_unref(out);
    }
    harness_clear(&h);
    Harness restarted = {.mux = h.mux};
    CHECK(harness_start(&restarted, 3), "restart same mux element");
    gate_close(&restarted.ctx);
    for (guint src = 0; src < 3; src++)
        CHECK(push_frame(&restarted, src), "queue source after restart");
    CHECK(gate_wait_blocked(&restarted.ctx, 2000), "wait for restarted batch");
    gate_open(&restarted.ctx);
    GstBuffer *out = g_async_queue_timeout_pop(restarted.ctx.q, 2000 * 1000);
    guint counts[MAX_IN];
    CHECK(batch_counts(out, counts, NULL) == 2 && counts[0] == 1 && counts[1] == 1,
          "restart resets balanced scheduling state");
    if (out)
        gst_buffer_unref(out);
    harness_stop(&restarted);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvmultistream_register(NULL), "register nvstreammux");
    test_file_batch_size_wins_over_later_property();
    test_property_batch_size_without_file_key();
    test_max_same_source_frames_two_sources();
    test_max_same_source_frames_one_source();
    test_priority_source_batched_first();
    test_round_robin_serves_skipped_source();
    test_no_config_file_keeps_fifo();
    test_no_config_file_balances_queued_sources();
    test_no_config_file_balances_gap_pads();
    test_no_config_rotates_when_sources_exceed_batch();
    test_sixteen_sources_fill_one_batch_of_sixteen();
    test_round_robin_fills_batch_from_fewer_sources();
    test_source_ahead_does_not_fill_the_batch();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvstreammux_batching: all checks passed\n");
    return 0;
}
