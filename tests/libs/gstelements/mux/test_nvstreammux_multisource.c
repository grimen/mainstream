/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Multi-source EOS / PTS contract for nvstreammux (and through nvstreamdemux).
 *
 * Written before the fix. Expected behaviour comes from the issue's DS 9.1 contract and
 * the Apache-2.0 fork (read as a contract, not copied):
 *  - utils/nvstreammux/nvstreammux.cpp push_loop / push_events: queued buffers are
 *    batched before the EOS queued behind them, and EOS goes downstream from the
 *    batching thread only when every pad is at EOS with an empty queue.
 *  - gst-nvmultistream2/gstnvstreammux_pads.cpp GstBatchBufferWrapper::push: the batch
 *    PTS is the muxer's own timeline (cur_frame_pts + pts_offset, stepped by the output
 *    frame duration; a repeat is bumped by GST_MSECOND / 4), not the PTS of whichever
 *    source happened to be first in the batch.
 *
 * Checks:
 *  - 2 sources x 10 frames, batch-size=2: every input frame leaves the mux before its
 *    EOS, each source's frame_num runs 0..9, and batch PTS never decreases.
 *  - the same through nvstreamdemux: 10 frames on each branch, PTS = input PTS.
 *  - the sources run in their own threads and every scenario repeats, so the
 *    EOS-vs-last-batch race is exercised. No wall-clock thresholds.
 *  - the frames left over when the last pad goes EOS are sent as a final,
 *    possibly partial batch at once, without waiting for batched-push-timeout.
 *  - per-pad backpressure (fork NvStreamMux::add_buffer -> SinkPad::wait_if_queue_full,
 *    max_buffer_count = batch size): while downstream holds the mux, a source can
 *    queue only about a batch of frames before its chain blocks (observed: a
 *    looping file source queued ~6000 frames).
 *  - releasing the sink pad of a source that reached EOS first lets its queued frames
 *    be batched (fork NvStreamMux::remove_pad waits, bounded, for the pad queue to
 *    drain) instead of dropping them - nvmultiurisrcbin removes a source on EOS.
 *  - a source removed on request is flushed first (gst-nvmultiurisrcbincreator.cpp
 *    s_nvmultiurisrcbincreator_remove_source_impl sends flush-start to its muxSinkPad
 *    before the state change; gst-nvmultistream2/gstnvstreammux.cpp sink_event takes
 *    FLUSH_START on one sink pad without flushing the other streams). A chain parked
 *    on backpressure for that pad must leave once the pad is flushing, and the pad's
 *    release does not wait for frames the flush discards, while downstream is held.
 */
#include <stdio.h>
#include <string.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include "gstnvstreammux.h"
#include "gstnvstreamdemux.h"
#include "gstnvdsmeta.h"
#include "gst-nvevent.h"

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

#define N_SRC 2
#define N_FRAMES 10
#define IN_W 320
#define IN_H 180
#define FRAME_DUR (GST_SECOND / 30)
#define ROUNDS 8

/* ------------------------------------------------------------ receiving pads */

typedef struct {
    GMutex lock;
    GCond cond;
    GQueue bufs; /* GstBuffer*, in arrival order */
    gboolean eos;
    guint after_eos;            /* buffers the chain saw after EOS (must stay 0) */
    guint deleted[N_SRC];       /* per-source PAD_DELETED events */
    guint stream_eos[N_SRC];    /* per-source STREAM_EOS events */
    guint after_deleted[N_SRC]; /* frames from a source after its deletion event */
    gboolean gate_closed;       /* hold the mux thread inside gst_pad_push */
    gboolean in_push;
} Recv;

static GstFlowReturn recv_chain(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    Recv *r = gst_pad_get_element_private(pad);
    (void)parent;
    g_mutex_lock(&r->lock);
    r->in_push = TRUE;
    g_cond_broadcast(&r->cond);
    while (r->gate_closed)
        g_cond_wait(&r->cond, &r->lock);
    r->in_push = FALSE;
    if (r->eos)
        r->after_eos++;
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(buf);
    for (NvDsMetaList *l = bm ? bm->frame_meta_list : NULL; l; l = l->next) {
        NvDsFrameMeta *fm = l->data;
        if (fm->source_id < N_SRC && r->deleted[fm->source_id])
            r->after_deleted[fm->source_id]++;
    }
    g_queue_push_tail(&r->bufs, buf);
    g_cond_broadcast(&r->cond);
    g_mutex_unlock(&r->lock);
    return GST_FLOW_OK;
}

static gboolean recv_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    Recv *r = gst_pad_get_element_private(pad);
    (void)parent;
    if ((guint)GST_EVENT_TYPE(event) == (guint)GST_NVEVENT_PAD_DELETED ||
        (guint)GST_EVENT_TYPE(event) == (guint)GST_NVEVENT_STREAM_EOS) {
        const GstStructure *st = gst_event_get_structure(event);
        guint source_id = N_SRC;
        if (st && gst_structure_get_uint(st, "source-id", &source_id) && source_id < N_SRC) {
            g_mutex_lock(&r->lock);
            if ((guint)GST_EVENT_TYPE(event) == (guint)GST_NVEVENT_PAD_DELETED)
                r->deleted[source_id]++;
            else
                r->stream_eos[source_id]++;
            g_cond_broadcast(&r->cond);
            g_mutex_unlock(&r->lock);
        }
    }
    if (GST_EVENT_TYPE(event) == GST_EVENT_EOS) {
        g_mutex_lock(&r->lock);
        r->eos = TRUE;
        g_cond_broadcast(&r->cond);
        g_mutex_unlock(&r->lock);
    }
    gst_event_unref(event);
    return TRUE;
}

static GstPad *recv_new(Recv *r)
{
    GstPad *p = gst_pad_new("sink", GST_PAD_SINK);
    memset(r, 0, sizeof(*r));
    g_mutex_init(&r->lock);
    g_cond_init(&r->cond);
    g_queue_init(&r->bufs);
    gst_pad_set_element_private(p, r);
    gst_pad_set_chain_function(p, recv_chain);
    gst_pad_set_event_function(p, recv_event);
    gst_pad_set_active(p, TRUE);
    return p;
}

/* Waits (bounded, generous) for EOS on the receiver. */
static gboolean recv_wait_eos(Recv *r, guint timeout_ms)
{
    gint64 end = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
    gboolean ok;
    g_mutex_lock(&r->lock);
    while (!r->eos && g_cond_wait_until(&r->cond, &r->lock, end))
        ;
    ok = r->eos;
    g_mutex_unlock(&r->lock);
    return ok;
}

/* Waits for at least n buffers; returns how many there are. */
static guint recv_wait_bufs(Recv *r, guint n, guint timeout_ms)
{
    gint64 end = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
    guint have;
    g_mutex_lock(&r->lock);
    while (g_queue_get_length(&r->bufs) < n && g_cond_wait_until(&r->cond, &r->lock, end))
        ;
    have = g_queue_get_length(&r->bufs);
    g_mutex_unlock(&r->lock);
    return have;
}

static gboolean recv_wait_deleted(Recv *r, guint source_id, guint n, guint timeout_ms)
{
    gint64 end = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
    gboolean ready;
    g_mutex_lock(&r->lock);
    while (r->deleted[source_id] < n && g_cond_wait_until(&r->cond, &r->lock, end))
        ;
    ready = r->deleted[source_id] >= n;
    g_mutex_unlock(&r->lock);
    return ready;
}

static void recv_free(Recv *r, GstPad *p)
{
    GstBuffer *b;
    gst_pad_set_active(p, FALSE);
    gst_object_unref(p);
    while ((b = g_queue_pop_head(&r->bufs)))
        gst_buffer_unref(b);
    g_mutex_clear(&r->lock);
    g_cond_clear(&r->cond);
}

/* ------------------------------------------------------------ sources */

typedef struct {
    GstPad *pad; /* our src pad, linked to the mux sink_%u */
    guint index;
    guint n_frames;
    GstClockTime pts0;
    gboolean ok;
} Source;

static GstBuffer *make_frame(guint src, guint i, GstClockTime pts0)
{
    GstVideoInfo info;
    GstBuffer *buf;
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_NV12, IN_W, IN_H);
    buf = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(buf, 0, (guint8)(16 + 40 * src + i), info.size);
    GST_BUFFER_PTS(buf) = pts0 + i * FRAME_DUR;
    GST_BUFFER_DURATION(buf) = FRAME_DUR;
    return buf;
}

static gboolean source_preamble(Source *s)
{
    GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width",
                                        G_TYPE_INT, IN_W, "height", G_TYPE_INT, IN_H, "framerate",
                                        GST_TYPE_FRACTION, 30, 1, NULL);
    GstSegment seg;
    gchar *sid = g_strdup_printf("mux-425-%u", s->index);
    gboolean ok = TRUE;
    gst_segment_init(&seg, GST_FORMAT_TIME);
    ok &= gst_pad_push_event(s->pad, gst_event_new_stream_start(sid));
    ok &= gst_pad_push_event(s->pad, gst_event_new_caps(caps));
    ok &= gst_pad_push_event(s->pad, gst_event_new_segment(&seg));
    gst_caps_unref(caps);
    g_free(sid);
    return ok;
}

static gboolean source_frames(Source *s)
{
    gboolean ok = TRUE;
    for (guint i = 0; i < s->n_frames; i++)
        ok &= gst_pad_push(s->pad, make_frame(s->index, i, s->pts0)) == GST_FLOW_OK;
    return ok;
}

/* One streaming thread per source, like a real upstream: preamble, frames, EOS. */
static gpointer source_thread(gpointer data)
{
    Source *s = data;
    s->ok = source_preamble(s) && source_frames(s);
    s->ok &= gst_pad_push_event(s->pad, gst_event_new_eos());
    return NULL;
}

/* ------------------------------------------------------------ fixture */

typedef struct {
    GstElement *mux;
    GstElement *demux; /* NULL: mux src -> recv[0] */
    GstPad *mux_sinks[N_SRC];
    GstPad *demux_srcs[N_SRC];
    Source src[N_SRC];
    Recv recv[N_SRC];
    GstPad *recv_pads[N_SRC];
    guint n_recv;
} Fixture;

static gboolean fixture_start(Fixture *f, gboolean with_demux, gint timeout_us)
{
    gboolean ok = TRUE;
    GstPad *msrc;
    memset(f, 0, sizeof(*f));
    f->mux = gst_element_factory_make("nvstreammux", NULL);
    ok &= f->mux != NULL;
    if (!ok)
        return FALSE;
    /* These tests intentionally retain all emitted buffers before draining the
     * fake sink queue, so provision enough output slots for each finite case. */
    g_object_set(f->mux, "batch-size", 2, "batched-push-timeout", timeout_us, "width", IN_W,
                 "height", IN_H, "buffer-pool-size", 32u, NULL);
    msrc = gst_element_get_static_pad(f->mux, "src");
    if (with_demux) {
        GstPad *dsink;
        f->demux = gst_element_factory_make("nvstreamdemux", NULL);
        ok &= f->demux != NULL;
        if (!ok) {
            gst_object_unref(msrc);
            return FALSE;
        }
        dsink = gst_element_get_static_pad(f->demux, "sink");
        ok &= gst_pad_link(msrc, dsink) == GST_PAD_LINK_OK;
        gst_object_unref(dsink);
        f->n_recv = N_SRC;
        for (guint i = 0; i < N_SRC; i++) {
            gchar *name = g_strdup_printf("src_%u", i);
            f->demux_srcs[i] = gst_element_request_pad_simple(f->demux, name);
            g_free(name);
            f->recv_pads[i] = recv_new(&f->recv[i]);
            ok &= f->demux_srcs[i] &&
                  gst_pad_link(f->demux_srcs[i], f->recv_pads[i]) == GST_PAD_LINK_OK;
        }
    }
    else {
        f->n_recv = 1;
        f->recv_pads[0] = recv_new(&f->recv[0]);
        ok &= gst_pad_link(msrc, f->recv_pads[0]) == GST_PAD_LINK_OK;
    }
    gst_object_unref(msrc);
    for (guint i = 0; i < N_SRC; i++) {
        gchar *name = g_strdup_printf("sink_%u", i);
        f->mux_sinks[i] = gst_element_request_pad_simple(f->mux, name);
        g_free(name);
        f->src[i].pad = gst_pad_new("src", GST_PAD_SRC);
        f->src[i].index = i;
        f->src[i].n_frames = N_FRAMES;
        gst_pad_set_active(f->src[i].pad, TRUE);
        ok &= f->mux_sinks[i] && gst_pad_link(f->src[i].pad, f->mux_sinks[i]) == GST_PAD_LINK_OK;
    }
    if (f->demux)
        ok &= gst_element_set_state(f->demux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
    ok &= gst_element_set_state(f->mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
    return ok;
}

static void fixture_stop(Fixture *f)
{
    gst_element_set_state(f->mux, GST_STATE_NULL);
    if (f->demux)
        gst_element_set_state(f->demux, GST_STATE_NULL);
    for (guint i = 0; i < N_SRC; i++) {
        gst_pad_set_active(f->src[i].pad, FALSE);
        gst_object_unref(f->src[i].pad);
        if (f->mux_sinks[i]) {
            gst_element_release_request_pad(f->mux, f->mux_sinks[i]);
            gst_object_unref(f->mux_sinks[i]);
        }
        if (f->demux_srcs[i])
            gst_object_unref(f->demux_srcs[i]);
    }
    for (guint i = 0; i < f->n_recv; i++)
        recv_free(&f->recv[i], f->recv_pads[i]);
    gst_object_unref(f->mux);
    if (f->demux)
        gst_object_unref(f->demux);
}

static void run_sources_threaded(Fixture *f)
{
    GThread *t[N_SRC];
    for (guint i = 0; i < N_SRC; i++)
        t[i] = g_thread_new("mux-425-src", source_thread, &f->src[i]);
    for (guint i = 0; i < N_SRC; i++)
        g_thread_join(t[i]);
    for (guint i = 0; i < N_SRC; i++)
        CHECK(f->src[i].ok, "source pushed preamble, frames and EOS");
}

/* Every frame of every source is in a batch that arrived before EOS; per
 * source frame_num 0..n-1 in order; batch PTS never decreases. */
static void check_mux_output(Recv *r, const guint *expect_frames)
{
    guint got[N_SRC] = {0};
    gboolean order_ok = TRUE, pts_ok = TRUE, meta_ok = TRUE, size_ok = TRUE;
    GstClockTime prev = GST_CLOCK_TIME_NONE;
    CHECK(r->after_eos == 0, "no batch arrives after EOS");
    for (GList *l = r->bufs.head; l; l = l->next) {
        GstBuffer *b = l->data;
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(b);
        GstClockTime pts = GST_BUFFER_PTS(b);
        if (!bm) {
            meta_ok = FALSE;
            continue;
        }
        if (bm->num_frames_in_batch == 0 || bm->num_frames_in_batch > 2)
            size_ok = FALSE;
        if (!GST_CLOCK_TIME_IS_VALID(pts) || (GST_CLOCK_TIME_IS_VALID(prev) && pts < prev))
            pts_ok = FALSE;
        prev = pts;
        for (NvDsMetaList *fl = bm->frame_meta_list; fl; fl = fl->next) {
            NvDsFrameMeta *fm = fl->data;
            if (fm->source_id >= N_SRC) {
                meta_ok = FALSE;
                continue;
            }
            if ((guint)fm->frame_num != got[fm->source_id])
                order_ok = FALSE;
            got[fm->source_id]++;
        }
    }
    CHECK(meta_ok, "every batch carries NvDsBatchMeta with a known source_id");
    CHECK(size_ok, "every batch holds 1..batch-size frames");
    for (guint s = 0; s < N_SRC; s++) {
        if (got[s] != expect_frames[s]) {
            fprintf(stderr, "  source %u: %u of %u frames left the mux\n", s, got[s],
                    expect_frames[s]);
            CHECK(0, "every input frame leaves the mux before EOS");
        }
    }
    CHECK(order_ok, "frame_num per source runs 0..n-1 in order");
    CHECK(pts_ok, "batch PTS is valid and never decreases");
}

/* ------------------------------------------------------------ tests */

/* 2 sources x 10 frames, batch-size 2, sources in their own threads. */
static void test_threaded_sources_all_frames_monotonic_pts(void)
{
    const guint expect[N_SRC] = {N_FRAMES, N_FRAMES};
    for (int round = 0; round < ROUNDS; round++) {
        Fixture f;
        if (!fixture_start(&f, FALSE, 33000)) {
            CHECK(0, "fixture start");
            fixture_stop(&f);
            return;
        }
        run_sources_threaded(&f);
        CHECK(recv_wait_eos(&f.recv[0], 20000), "EOS reaches downstream");
        check_mux_output(&f.recv[0], expect);
        fixture_stop(&f);
    }
}

/* The same through nvstreamdemux: each branch gets its 10 frames, PTS = input
 * PTS in order, and EOS after them. */
static void test_threaded_sources_through_demux(void)
{
    for (int round = 0; round < ROUNDS; round++) {
        Fixture f;
        if (!fixture_start(&f, TRUE, 33000)) {
            CHECK(0, "fixture start (demux)");
            fixture_stop(&f);
            return;
        }
        f.src[1].pts0 = 5 * GST_SECOND; /* different timelines per source */
        run_sources_threaded(&f);
        for (guint s = 0; s < N_SRC; s++) {
            Recv *r = &f.recv[s];
            guint i = 0;
            gboolean pts_ok = TRUE;
            CHECK(recv_wait_eos(r, 20000), "EOS reaches every demux branch");
            CHECK(r->after_eos == 0, "no frame reaches a demux branch after EOS");
            if (g_queue_get_length(&r->bufs) != N_FRAMES) {
                fprintf(stderr, "  round %d: demux src_%u got %u of %u frames\n", round, s,
                        g_queue_get_length(&r->bufs), N_FRAMES);
                CHECK(0, "every frame reaches its demux branch");
            }
            for (GList *l = r->bufs.head; l; l = l->next, i++)
                if (GST_BUFFER_PTS((GstBuffer *)l->data) != f.src[s].pts0 + i * FRAME_DUR)
                    pts_ok = FALSE;
            CHECK(pts_ok, "demux branch PTS = input PTS, in order");
        }
        fixture_stop(&f);
    }
}

/* Deterministic interleaving: all of source 0, then all of source 1, both on
 * the same timeline. FIFO batches {0,0}x5 then {1,1}x5: the batch PTS must not
 * step back when source 1's batches start. */
static void test_sequential_sources_pts_never_decreases(void)
{
    const guint expect[N_SRC] = {N_FRAMES, N_FRAMES};
    Fixture f;
    if (!fixture_start(&f, FALSE, 33000)) {
        CHECK(0, "fixture start");
        fixture_stop(&f);
        return;
    }
    for (guint i = 0; i < N_SRC; i++)
        CHECK(source_preamble(&f.src[i]), "preamble");
    for (guint i = 0; i < N_SRC; i++)
        CHECK(source_frames(&f.src[i]), "frames");
    for (guint i = 0; i < N_SRC; i++)
        CHECK(gst_pad_push_event(f.src[i].pad, gst_event_new_eos()), "EOS");
    CHECK(recv_wait_eos(&f.recv[0], 20000), "EOS reaches downstream");
    check_mux_output(&f.recv[0], expect);
    fixture_stop(&f);
}

typedef struct {
    Fixture *f;
    gboolean ok;
} EosJob;

static gpointer eos_all_thread(gpointer data)
{
    EosJob *j = data;
    j->ok = TRUE;
    for (guint i = 0; i < N_SRC; i++)
        j->ok &= gst_pad_push_event(j->f->src[i].pad, gst_event_new_eos());
    return NULL;
}

/* batched-push-timeout (4 s) far longer than the wait below: 3 frames at
 * batch-size 2 give one full batch; the leftover frame must be flushed as a
 * final partial batch as soon as the last pad is at EOS, then EOS follows.
 * The 2 s bound is only a ceiling for "did not wait for the timeout"; the
 * expected latency is one batch compose. */
static void test_eos_flushes_partial_batch_immediately(void)
{
    const guint expect[N_SRC] = {2, 1};
    Fixture f;
    EosJob job;
    GThread *t;
    gboolean early_eos;
    if (!fixture_start(&f, FALSE, 4000000)) {
        CHECK(0, "fixture start");
        fixture_stop(&f);
        return;
    }
    for (guint i = 0; i < N_SRC; i++)
        CHECK(source_preamble(&f.src[i]), "preamble");
    f.src[0].n_frames = 2;
    f.src[1].n_frames = 1;
    CHECK(source_frames(&f.src[0]), "frames sink_0");
    CHECK(source_frames(&f.src[1]), "frames sink_1");
    CHECK(recv_wait_bufs(&f.recv[0], 1, 5000) >= 1, "the full batch goes out");
    job.f = &f;
    t = g_thread_new("mux-425-eos", eos_all_thread, &job);
    early_eos = recv_wait_eos(&f.recv[0], 2000);
    CHECK(early_eos, "EOS goes downstream without waiting for batched-push-timeout");
    /* Let a timeout-driven mux finish too, so teardown never races the EOS. */
    CHECK(recv_wait_eos(&f.recv[0], 20000), "EOS reaches downstream");
    g_thread_join(t);
    CHECK(job.ok, "EOS events accepted");
    check_mux_output(&f.recv[0], expect);
    fixture_stop(&f);
}

static void gate_set(Recv *r, gboolean closed)
{
    g_mutex_lock(&r->lock);
    r->gate_closed = closed;
    g_cond_broadcast(&r->cond);
    g_mutex_unlock(&r->lock);
}

static gboolean gate_wait_blocked(Recv *r, guint timeout_ms)
{
    gint64 end = g_get_monotonic_time() + (gint64)timeout_ms * 1000;
    gboolean ok;
    g_mutex_lock(&r->lock);
    while (!r->in_push && g_cond_wait_until(&r->cond, &r->lock, end))
        ;
    ok = r->in_push;
    g_mutex_unlock(&r->lock);
    return ok;
}

typedef struct {
    Source *src;
    guint n;
    gint returned; /* atomic: pushes that came back */
    gboolean ok;
} Flood;

static gpointer flood_thread(gpointer data)
{
    Flood *fl = data;
    fl->ok = TRUE;
    for (guint i = 0; i < fl->n; i++) {
        fl->ok &= gst_pad_push(fl->src->pad, make_frame(fl->src->index, i, 0)) == GST_FLOW_OK;
        g_atomic_int_inc(&fl->returned);
    }
    return NULL;
}

/* batch-size 2, downstream parked on the first batch: a source pushing 40
 * frames must be blocked after about one batch worth of queued frames (the
 * fork lets a pad hold max_buffer_count + 1 = 3). The bound is on a count, not
 * on time: waiting longer can only let it grow if backpressure is missing.
 * After the gate opens every frame is delivered, in order. */
static void test_backpressure_bounds_pad_queue(void)
{
    const guint n = 40;
    Fixture f;
    Flood fl;
    GThread *t;
    gint returned;
    if (!fixture_start(&f, FALSE, 4000000)) {
        CHECK(0, "fixture start");
        fixture_stop(&f);
        return;
    }
    CHECK(source_preamble(&f.src[0]), "preamble sink_0");
    CHECK(source_preamble(&f.src[1]), "preamble sink_1");
    gate_set(&f.recv[0], TRUE);
    fl.src = &f.src[0];
    fl.n = n;
    fl.returned = 0;
    t = g_thread_new("mux-flood", flood_thread, &fl);
    CHECK(gate_wait_blocked(&f.recv[0], 5000), "first batch parked downstream");
    g_usleep(300 * 1000);
    returned = g_atomic_int_get(&fl.returned);
    if (returned > 6)
        fprintf(stderr, "  %d of %u pushes returned while downstream was blocked\n", returned, n);
    CHECK(returned <= 6, "sink pad blocks once about a batch of frames is queued");
    gate_set(&f.recv[0], FALSE);
    g_thread_join(t);
    CHECK(fl.ok, "all pushes accepted once downstream drains");
    CHECK(gst_pad_push_event(f.src[1].pad, gst_event_new_eos()), "EOS sink_1");
    CHECK(gst_pad_push_event(f.src[0].pad, gst_event_new_eos()), "EOS sink_0");
    CHECK(recv_wait_eos(&f.recv[0], 20000), "EOS reaches downstream");
    {
        const guint expect[N_SRC] = {n, 0};
        check_mux_output(&f.recv[0], expect);
    }
    fixture_stop(&f);
}

/* sink_1 queues one frame (batch-size 2 not reached, 1 s timeout pending),
 * goes EOS and is released at once, as nvmultiurisrcbin does on a source's
 * EOS. The frame must still leave the mux; then sink_0 carries on. */
static void test_release_after_eos_keeps_queued_frames(void)
{
    Fixture f;
    guint got[N_SRC] = {0};
    if (!fixture_start(&f, FALSE, 1000000)) {
        CHECK(0, "fixture start");
        fixture_stop(&f);
        return;
    }
    CHECK(source_preamble(&f.src[0]), "preamble sink_0");
    CHECK(source_preamble(&f.src[1]), "preamble sink_1");
    CHECK(gst_pad_push(f.src[1].pad, make_frame(1, 0, 0)) == GST_FLOW_OK, "push sink_1");
    CHECK(gst_pad_push_event(f.src[1].pad, gst_event_new_eos()), "EOS sink_1");
    gst_pad_unlink(f.src[1].pad, f.mux_sinks[1]);
    gst_element_release_request_pad(f.mux, f.mux_sinks[1]);
    gst_object_unref(f.mux_sinks[1]);
    f.mux_sinks[1] = NULL;
    f.src[0].n_frames = 2;
    CHECK(source_frames(&f.src[0]), "frames sink_0");
    CHECK(gst_pad_push_event(f.src[0].pad, gst_event_new_eos()), "EOS sink_0");
    CHECK(recv_wait_eos(&f.recv[0], 20000), "EOS reaches downstream");
    for (GList *l = f.recv[0].bufs.head; l; l = l->next) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(l->data);
        for (NvDsMetaList *fl = bm ? bm->frame_meta_list : NULL; fl; fl = fl->next) {
            NvDsFrameMeta *fm = fl->data;
            if (fm->source_id < N_SRC)
                got[fm->source_id]++;
        }
    }
    CHECK(got[1] == 1, "the released source's queued frame is batched, not dropped");
    CHECK(got[0] == 2, "the remaining source's frames are batched");
    CHECK(f.recv[0].stream_eos[1] == 1, "released source retains natural stream EOS");
    CHECK(f.recv[0].deleted[1] == 0, "natural EOS does not emit PAD_DELETED");
    fixture_stop(&f);
}

/* A peer can be at EOS before the final live source is removed. Natural
 * EOS may also make the source bin remove that peer first; app/quit can allow
 * pipeline EOS after both pads are gone. All paths must complete EOS. */
static void test_removing_last_live_source_completes_pipeline_eos(void)
{
    for (guint mode = 0; mode < 3; mode++) {
        Fixture f;
        if (!fixture_start(&f, FALSE, 33000)) {
            CHECK(0, "fixture start");
            fixture_stop(&f);
            return;
        }
        if (mode == 2)
            g_object_set(f.mux, "drop-pipeline-eos", TRUE, NULL);
        CHECK(source_preamble(&f.src[0]), "preamble sink_0");
        CHECK(source_preamble(&f.src[1]), "preamble sink_1");
        CHECK(gst_pad_push(f.src[0].pad, make_frame(0, 0, 0)) == GST_FLOW_OK, "source 0 frame");
        CHECK(gst_pad_push(f.src[1].pad, make_frame(1, 0, 0)) == GST_FLOW_OK, "source 1 frame");
        CHECK(recv_wait_bufs(&f.recv[0], 1, 5000) >= 1, "both sources leave the mux");
        CHECK(gst_pad_push_event(f.src[0].pad, gst_event_new_eos()), "source 0 natural EOS");
        if (mode != 0) {
            gst_pad_unlink(f.src[0].pad, f.mux_sinks[0]);
            gst_element_release_request_pad(f.mux, f.mux_sinks[0]);
            gst_object_unref(f.mux_sinks[0]);
            f.mux_sinks[0] = NULL;
        }
        gst_pad_unlink(f.src[1].pad, f.mux_sinks[1]);
        gst_element_release_request_pad(f.mux, f.mux_sinks[1]);
        gst_object_unref(f.mux_sinks[1]);
        f.mux_sinks[1] = NULL;
        if (mode == 2)
            g_object_set(f.mux, "drop-pipeline-eos", FALSE, NULL);
        CHECK(recv_wait_eos(&f.recv[0], 5000), "last live source removal completes pipeline EOS");
        CHECK(f.recv[0].stream_eos[0] == 1, "ended source retains stream EOS");
        CHECK(f.recv[0].deleted[1] == 1, "removed live source emits PAD_DELETED");
        fixture_stop(&f);
    }
}

typedef struct {
    Fixture *f;
    gint started;
    gint returned;
} ReleaseJob;

static gpointer release_thread(gpointer data)
{
    ReleaseJob *job = data;
    g_atomic_int_set(&job->started, TRUE);
    gst_element_release_request_pad(job->f->mux, job->f->mux_sinks[1]);
    g_atomic_int_set(&job->returned, TRUE);
    return NULL;
}

/* A timed-out release must not retire a source while its last batch is still
 * held by downstream. PAD_DELETED must follow that batch after the gate opens. */
static void test_release_timeout_orders_pad_deleted_after_inflight(void)
{
    Fixture f;
    ReleaseJob job = {0};
    GThread *thread;
    guint deleted_while_blocked;
    gint returned_while_blocked;
    if (!fixture_start(&f, FALSE, 33000)) {
        CHECK(0, "fixture start");
        fixture_stop(&f);
        return;
    }
    CHECK(source_preamble(&f.src[0]), "preamble sink_0");
    CHECK(source_preamble(&f.src[1]), "preamble sink_1");
    gate_set(&f.recv[0], TRUE);
    f.src[1].n_frames = 2;
    CHECK(source_frames(&f.src[1]), "two source-1 frames queued");
    CHECK(gate_wait_blocked(&f.recv[0], 5000), "source-1 batch parked downstream");
    gst_pad_unlink(f.src[1].pad, f.mux_sinks[1]);
    job.f = &f;
    thread = g_thread_new("mux-release-timeout", release_thread, &job);
    gint64 start_deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    while (!g_atomic_int_get(&job.started) && g_get_monotonic_time() < start_deadline)
        g_usleep(1000);
    CHECK(g_atomic_int_get(&job.started), "pad-release thread started");
    g_usleep(6000 * 1000); /* exceeds release_pad's five-second queue wait */
    g_mutex_lock(&f.recv[0].lock);
    deleted_while_blocked = f.recv[0].deleted[1];
    g_mutex_unlock(&f.recv[0].lock);
    returned_while_blocked = g_atomic_int_get(&job.returned);
    CHECK(returned_while_blocked, "request-pad release returns after its bounded wait");
    CHECK(deleted_while_blocked == 0, "PAD_DELETED waits for source-1 in-flight batch");
    gate_set(&f.recv[0], FALSE);
    g_thread_join(thread);
    CHECK(g_atomic_int_get(&job.returned), "request-pad release finished");
    CHECK(recv_wait_bufs(&f.recv[0], 1, 5000) >= 1, "held batch reaches downstream");
    CHECK(recv_wait_deleted(&f.recv[0], 1, 1, 5000), "PAD_DELETED follows the held batch");
    g_mutex_lock(&f.recv[0].lock);
    CHECK(f.recv[0].deleted[1] == 1, "one PAD_DELETED follows the batch");
    CHECK(f.recv[0].after_deleted[1] == 0, "no source-1 frame follows PAD_DELETED");
    g_mutex_unlock(&f.recv[0].lock);
    gst_object_unref(f.mux_sinks[1]);
    f.mux_sinks[1] = NULL;
    fixture_stop(&f);
}

typedef struct {
    GstElement *mux;
    GstPad *sink;
    gint done; /* atomic */
} FlushReleaseJob;

/* What nvmultiurisrcbin does for an API removal: deactivate (flush) the sink
 * pad, which waits for its streaming thread, then release it. */
static gpointer flush_release_thread(gpointer data)
{
    FlushReleaseJob *job = data;
    gst_pad_set_active(job->sink, FALSE);
    gst_element_release_request_pad(job->mux, job->sink);
    g_atomic_int_set(&job->done, TRUE);
    return NULL;
}

/* batch-size 2, downstream parked on the first batch, sink_1 flooded so its
 * chain blocks on the full pad queue holding the sink STREAM_LOCK. Flushing and
 * releasing sink_1 must finish while downstream is still held (well under the
 * five-second drain bound), the flood ends with FLUSHING, and sink_0 still
 * carries frames to EOS afterwards. */
static void test_flushed_pad_releases_parked_chain(void)
{
    Fixture f;
    Flood fl;
    FlushReleaseJob job = {0};
    GThread *flood, *rel;
    if (!fixture_start(&f, FALSE, 4000000)) {
        CHECK(0, "fixture start");
        fixture_stop(&f);
        return;
    }
    CHECK(source_preamble(&f.src[0]), "preamble sink_0");
    CHECK(source_preamble(&f.src[1]), "preamble sink_1");
    gate_set(&f.recv[0], TRUE);
    fl.src = &f.src[1];
    fl.n = 40;
    fl.returned = 0;
    flood = g_thread_new("mux-flood-1", flood_thread, &fl);
    CHECK(gate_wait_blocked(&f.recv[0], 5000), "first batch parked downstream");
    g_usleep(300 * 1000); /* let sink_1 fill its queue and block */
    CHECK(g_atomic_int_get(&fl.returned) < (gint)fl.n, "sink_1 chain is blocked");
    job.mux = f.mux;
    job.sink = f.mux_sinks[1];
    rel = g_thread_new("mux-flush-release", flush_release_thread, &job);
    gint64 end = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
    while (!g_atomic_int_get(&job.done) && g_get_monotonic_time() < end)
        g_usleep(1000);
    CHECK(g_atomic_int_get(&job.done), "flush + release return while downstream is held");
    gate_set(&f.recv[0], FALSE);
    g_thread_join(rel);
    g_thread_join(flood);
    CHECK(!fl.ok, "the flooding source sees FLUSHING once its pad is flushed");
    gst_pad_unlink(f.src[1].pad, f.mux_sinks[1]);
    gst_object_unref(f.mux_sinks[1]);
    f.mux_sinks[1] = NULL;
    f.src[0].n_frames = 4;
    CHECK(source_frames(&f.src[0]), "sink_0 frames after the removal");
    CHECK(gst_pad_push_event(f.src[0].pad, gst_event_new_eos()), "EOS sink_0");
    CHECK(recv_wait_eos(&f.recv[0], 20000), "EOS reaches downstream");
    fixture_stop(&f);
}

/* gst-nvevent.h makes stream-EOS STICKY | STICKY_MULTI so it survives a leaky queue.
 * Once both sources end, the mux src pad's sticky store keeps one stream-EOS per
 * source rather than the last one only. */
static void test_stream_eos_sticky_per_source(void)
{
    Fixture f;
    GstPad *msrc;
    guint seen = 0, mask = 0;
    if (!fixture_start(&f, FALSE, 33000)) {
        CHECK(0, "fixture start");
        fixture_stop(&f);
        return;
    }
    run_sources_threaded(&f);
    CHECK(recv_wait_eos(&f.recv[0], 5000), "pipeline EOS");
    msrc = gst_element_get_static_pad(f.mux, "src");
    for (guint i = 0; i < 4; i++) {
        GstEvent *e = gst_pad_get_sticky_event(msrc, (GstEventType)GST_NVEVENT_STREAM_EOS, i);
        guint id = 0;
        if (!e)
            continue;
        seen++;
        gst_nvevent_parse_stream_eos(e, &id);
        mask |= 1u << (id & 31u);
        gst_event_unref(e);
    }
    gst_object_unref(msrc);
    CHECK(seen == N_SRC && mask == 3u, "mux src pad keeps one sticky stream-EOS per source");
    fixture_stop(&f);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvmultistream_register(NULL), "register nvstreammux / nvstreamdemux");
    test_sequential_sources_pts_never_decreases();
    test_eos_flushes_partial_batch_immediately();
    test_threaded_sources_all_frames_monotonic_pts();
    test_threaded_sources_through_demux();
    test_backpressure_bounds_pad_queue();
    test_release_after_eos_keeps_queued_frames();
    test_release_timeout_orders_pad_deleted_after_inflight();
    test_flushed_pad_releases_parked_chain();
    test_removing_last_live_source_completes_pipeline_eos();
    test_stream_eos_sticky_per_source();
    if (g_fail) {
        fprintf(stderr, "%d checks failed\n", g_fail);
        return 1;
    }
    printf("nvstreammux_multisource: all checks passed\n");
    return 0;
}
