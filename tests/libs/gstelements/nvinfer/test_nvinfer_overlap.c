/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract (nvinfer_overlap.h): at most two jobs are admitted; each job is
 * published once, oldest first, as soon as it and every older job completed,
 * without waiting for further input; publication is never concurrent; flush
 * and stop publish nothing more and release every admitted job exactly once.
 */
#include "nvinfer_overlap.h"

#include <stdio.h>
#include <string.h>

static int g_fail;
#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, (msg));                        \
            g_fail++;                                                                              \
        }                                                                                          \
    } while (0)

typedef struct {
    GMutex lock;
    GCond cond;
    gboolean release_first;
    gboolean second_done;
    guint active;
    guint max_active;
    guint freed;
    guint published[4];
    guint n_published;
    guint publishing;
    guint max_publishing;
    gboolean hold_publish;
} TestContext;

typedef struct {
    TestContext *ctx;
    guint id;
    gboolean block;
} TestJob;

static gboolean process_job(gpointer data, guint slot, gpointer user_data)
{
    (void)slot;
    (void)user_data;
    TestJob *job = data;
    TestContext *ctx = job->ctx;
    g_mutex_lock(&ctx->lock);
    ctx->active++;
    if (ctx->active > ctx->max_active)
        ctx->max_active = ctx->active;
    g_cond_broadcast(&ctx->cond);
    if (job->block) {
        while (!ctx->release_first)
            g_cond_wait(&ctx->cond, &ctx->lock);
    }
    if (job->id == 2)
        ctx->second_done = TRUE;
    ctx->active--;
    g_cond_broadcast(&ctx->cond);
    g_mutex_unlock(&ctx->lock);
    return TRUE;
}

static GstFlowReturn publish_job(gpointer data, gpointer user_data)
{
    (void)user_data;
    TestJob *job = data;
    TestContext *ctx = job->ctx;
    g_mutex_lock(&ctx->lock);
    ctx->publishing++;
    if (ctx->publishing > ctx->max_publishing)
        ctx->max_publishing = ctx->publishing;
    if (ctx->n_published < 4)
        ctx->published[ctx->n_published] = job->id;
    ctx->n_published++;
    g_cond_broadcast(&ctx->cond);
    /* A blocked downstream: the push does not return until released. */
    while (ctx->hold_publish)
        g_cond_wait(&ctx->cond, &ctx->lock);
    ctx->publishing--;
    g_mutex_unlock(&ctx->lock);
    return GST_FLOW_OK;
}

/* Bounded so a scheduler that never publishes fails instead of hanging. */
static gboolean wait_for_published(TestContext *ctx, guint count)
{
    gint64 deadline = g_get_monotonic_time() + 10 * G_TIME_SPAN_SECOND;
    gboolean reached = TRUE;
    g_mutex_lock(&ctx->lock);
    while (ctx->n_published < count && reached)
        reached = g_cond_wait_until(&ctx->cond, &ctx->lock, deadline);
    reached = ctx->n_published >= count;
    g_mutex_unlock(&ctx->lock);
    return reached;
}

static void free_job(gpointer data, gpointer user_data)
{
    (void)user_data;
    TestJob *job = data;
    g_mutex_lock(&job->ctx->lock);
    job->ctx->freed++;
    g_mutex_unlock(&job->ctx->lock);
    g_free(job);
}

static NvInferOverlap *make_overlap(TestContext *ctx, NvInferOverlapPublish publish)
{
    memset(ctx, 0, sizeof *ctx);
    g_mutex_init(&ctx->lock);
    g_cond_init(&ctx->cond);
    NvInferOverlap *overlap = nvinfer_overlap_new(process_job, publish, free_job, NULL);
    CHECK(overlap && nvinfer_overlap_start(overlap), "start two overlap workers");
    return overlap;
}

static void clear_overlap(NvInferOverlap *overlap, TestContext *ctx)
{
    nvinfer_overlap_free(overlap);
    g_cond_clear(&ctx->cond);
    g_mutex_clear(&ctx->lock);
}

static TestJob *new_job(TestContext *ctx, guint id, gboolean block)
{
    TestJob *job = g_new0(TestJob, 1);
    job->ctx = ctx;
    job->id = id;
    job->block = block;
    return job;
}

static void wait_for_active_job(TestContext *ctx)
{
    g_mutex_lock(&ctx->lock);
    while (ctx->active == 0)
        g_cond_wait(&ctx->cond, &ctx->lock);
    g_mutex_unlock(&ctx->lock);
}

typedef struct {
    NvInferOverlap *overlap;
    TestJob *job;
} SubmitArgs;

static gpointer submit_second(gpointer data)
{
    SubmitArgs *args = data;
    return GINT_TO_POINTER(nvinfer_overlap_submit(args->overlap, args->job));
}

static void test_reversed_completion_preserves_order(void)
{
    TestContext ctx;
    NvInferOverlap *overlap = make_overlap(&ctx, publish_job);
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 1, TRUE)) == GST_FLOW_OK,
          "first job admitted without publication");
    wait_for_active_job(&ctx);
    TestJob *second = new_job(&ctx, 2, FALSE);
    SubmitArgs args = {overlap, second};
    GThread *thread = g_thread_new("overlap-second", submit_second, &args);
    g_mutex_lock(&ctx.lock);
    while (!ctx.second_done)
        g_cond_wait(&ctx.cond, &ctx.lock);
    CHECK(ctx.n_published == 0, "later completion cannot overtake oldest job");
    CHECK(nvinfer_overlap_inflight(overlap) == 2, "two jobs remain admitted");
    ctx.release_first = TRUE;
    g_cond_broadcast(&ctx.cond);
    g_mutex_unlock(&ctx.lock);
    CHECK(GPOINTER_TO_INT(g_thread_join(thread)) == GST_FLOW_OK, "second submission succeeds");
    CHECK(ctx.published[0] == 1, "oldest job publishes first");
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_OK, "drain second job");
    CHECK(ctx.n_published == 2 && ctx.published[1] == 2, "later job publishes second");
    CHECK(ctx.max_active == 2, "both slots execute concurrently");
    CHECK(ctx.freed == 2, "both jobs released after publication");
    clear_overlap(overlap, &ctx);
}

/* The source may stall after any buffer: a finished job must reach downstream
 * without a second submission, a drain, or an event. */
static void test_completed_job_publishes_without_further_input(void)
{
    TestContext ctx;
    NvInferOverlap *overlap = make_overlap(&ctx, publish_job);
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 1, FALSE)) == GST_FLOW_OK,
          "single job admitted");
    CHECK(wait_for_published(&ctx, 1), "finished job publishes with no further input");
    CHECK(ctx.published[0] == 1, "the admitted job is the one published");
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_OK, "drain after publication succeeds");
    CHECK(ctx.n_published == 1, "drain does not publish the job a second time");
    CHECK(nvinfer_overlap_inflight(overlap) == 0 && ctx.freed == 1,
          "drain leaves no admitted jobs");
    clear_overlap(overlap, &ctx);
}

/* Two admitted jobs finishing out of order still reach downstream oldest
 * first, one at a time, when no third input ever arrives. */
static void test_stalled_input_publishes_admitted_jobs_in_order(void)
{
    TestContext ctx;
    NvInferOverlap *overlap = make_overlap(&ctx, publish_job);
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 1, TRUE)) == GST_FLOW_OK,
          "blocking oldest job admitted");
    wait_for_active_job(&ctx);
    SubmitArgs args = {overlap, new_job(&ctx, 2, FALSE)};
    GThread *thread = g_thread_new("overlap-second-stall", submit_second, &args);
    g_mutex_lock(&ctx.lock);
    while (!ctx.second_done)
        g_cond_wait(&ctx.cond, &ctx.lock);
    CHECK(ctx.n_published == 0, "newer result waits for the oldest job");
    ctx.release_first = TRUE;
    g_cond_broadcast(&ctx.cond);
    g_mutex_unlock(&ctx.lock);
    CHECK(GPOINTER_TO_INT(g_thread_join(thread)) == GST_FLOW_OK, "second submission succeeds");
    CHECK(wait_for_published(&ctx, 2), "both jobs publish with no further input");
    CHECK(ctx.published[0] == 1 && ctx.published[1] == 2, "publication keeps input order");
    CHECK(ctx.max_publishing == 1, "publication is never concurrent");
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_OK && ctx.freed == 2,
          "both jobs released after publication");
    clear_overlap(overlap, &ctx);
}

typedef struct {
    NvInferOverlap *overlap;
    TestContext *ctx;
    gboolean returned;
} BlockedSubmit;

static gpointer submit_behind_blocked_downstream(gpointer data)
{
    BlockedSubmit *blocked = data;
    GstFlowReturn flow = nvinfer_overlap_submit(blocked->overlap, new_job(blocked->ctx, 2, FALSE));
    g_mutex_lock(&blocked->ctx->lock);
    blocked->returned = TRUE;
    g_mutex_unlock(&blocked->ctx->lock);
    return GINT_TO_POINTER(flow);
}

/* A buffer still being pushed downstream stays admitted: a blocked downstream
 * applies backpressure at two admitted jobs and loses neither. */
static void test_blocked_downstream_bounds_admission(void)
{
    TestContext ctx;
    NvInferOverlap *overlap = make_overlap(&ctx, publish_job);
    g_mutex_lock(&ctx.lock);
    ctx.hold_publish = TRUE;
    g_mutex_unlock(&ctx.lock);
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 1, FALSE)) == GST_FLOW_OK,
          "first job admitted");
    CHECK(wait_for_published(&ctx, 1), "first job reaches the blocked downstream");
    CHECK(nvinfer_overlap_inflight(overlap) == 1, "job stays admitted while downstream holds it");
    BlockedSubmit blocked = {overlap, &ctx, FALSE};
    GThread *thread =
        g_thread_new("overlap-backpressure", submit_behind_blocked_downstream, &blocked);
    g_mutex_lock(&ctx.lock);
    while (!ctx.second_done)
        g_cond_wait(&ctx.cond, &ctx.lock);
    CHECK(!blocked.returned, "second admission waits for the blocked downstream");
    CHECK(ctx.n_published == 1, "second job is not pushed past the blocked one");
    ctx.hold_publish = FALSE;
    g_cond_broadcast(&ctx.cond);
    g_mutex_unlock(&ctx.lock);
    CHECK(GPOINTER_TO_INT(g_thread_join(thread)) == GST_FLOW_OK,
          "admission resumes when downstream accepts the buffer");
    CHECK(wait_for_published(&ctx, 2), "second job publishes after the first");
    CHECK(ctx.published[0] == 1 && ctx.published[1] == 2, "backpressure keeps input order");
    CHECK(ctx.max_publishing == 1, "publication is never concurrent");
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_OK && ctx.freed == 2,
          "no job lost or released twice under backpressure");
    clear_overlap(overlap, &ctx);
}

static gpointer stop_overlap(gpointer data)
{
    nvinfer_overlap_stop(data);
    return NULL;
}

static void test_flush_wakes_blocked_admission(void)
{
    TestContext ctx;
    NvInferOverlap *overlap = make_overlap(&ctx, publish_job);
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 1, TRUE)) == GST_FLOW_OK,
          "blocking job admitted before flush");
    wait_for_active_job(&ctx);
    SubmitArgs args = {overlap, new_job(&ctx, 2, FALSE)};
    GThread *submit = g_thread_new("overlap-second-flush", submit_second, &args);
    g_mutex_lock(&ctx.lock);
    while (!ctx.second_done)
        g_cond_wait(&ctx.cond, &ctx.lock);
    g_mutex_unlock(&ctx.lock);
    nvinfer_overlap_flush(overlap);
    CHECK(GPOINTER_TO_INT(g_thread_join(submit)) == GST_FLOW_FLUSHING,
          "flush wakes blocked admission");
    g_mutex_lock(&ctx.lock);
    ctx.release_first = TRUE;
    g_cond_broadcast(&ctx.cond);
    g_mutex_unlock(&ctx.lock);
    nvinfer_overlap_stop(overlap);
    CHECK(ctx.n_published == 0, "flush publishes no pending buffer");
    CHECK(ctx.freed == 2, "flush and stop release both jobs");
    clear_overlap(overlap, &ctx);
}

static void test_stop_with_occupied_slots(void)
{
    TestContext ctx;
    NvInferOverlap *overlap = make_overlap(&ctx, publish_job);
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 1, TRUE)) == GST_FLOW_OK,
          "blocking job admitted");
    wait_for_active_job(&ctx);
    TestJob *second = new_job(&ctx, 2, FALSE);
    SubmitArgs args = {overlap, second};
    GThread *submit = g_thread_new("overlap-second-stop", submit_second, &args);
    g_mutex_lock(&ctx.lock);
    while (!ctx.second_done)
        g_cond_wait(&ctx.cond, &ctx.lock);
    g_mutex_unlock(&ctx.lock);
    GThread *stop = g_thread_new("overlap-stop", stop_overlap, overlap);
    CHECK(GPOINTER_TO_INT(g_thread_join(submit)) == GST_FLOW_FLUSHING,
          "stop wakes admission before the blocked provider is released");
    g_mutex_lock(&ctx.lock);
    ctx.release_first = TRUE;
    g_cond_broadcast(&ctx.cond);
    g_mutex_unlock(&ctx.lock);
    g_thread_join(stop);
    CHECK(ctx.n_published == 0, "stop publishes no partial metadata");
    CHECK(ctx.freed == 2, "stop releases both occupied slots");
    CHECK(nvinfer_overlap_inflight(overlap) == 0, "stop leaves no admitted jobs");
    clear_overlap(overlap, &ctx);
}

static void test_repeated_stop_allows_restart(void)
{
    TestContext ctx;
    NvInferOverlap *overlap = make_overlap(&ctx, publish_job);
    nvinfer_overlap_stop(overlap);
    nvinfer_overlap_stop(overlap);
    CHECK(nvinfer_overlap_start(overlap), "restart after repeated stop");
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 1, FALSE)) == GST_FLOW_OK,
          "restart admits new work");
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_OK, "restart drains new work");
    CHECK(ctx.n_published == 1 && ctx.freed == 1,
          "repeated stop leaves no stale worker sentinel or retained job");
    clear_overlap(overlap, &ctx);
}

static GstFlowReturn reject_job(gpointer data, gpointer user_data)
{
    (void)data;
    (void)user_data;
    return GST_FLOW_ERROR;
}

static void test_downstream_error_stops_admission(void)
{
    TestContext ctx;
    NvInferOverlap *overlap = make_overlap(&ctx, reject_job);
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 1, FALSE)) == GST_FLOW_OK,
          "job admitted before downstream error");
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_ERROR, "downstream error propagates");
    TestJob *rejected = new_job(&ctx, 2, FALSE);
    CHECK(nvinfer_overlap_submit(overlap, rejected) == GST_FLOW_ERROR,
          "latched downstream error rejects new work");
    CHECK(ctx.freed == 2, "rejected and completed jobs have exactly one owner cleanup");
    clear_overlap(overlap, &ctx);
}

static GstFlowReturn reject_counted_job(gpointer data, gpointer user_data)
{
    (void)user_data;
    TestJob *job = data;
    g_mutex_lock(&job->ctx->lock);
    job->ctx->n_published++;
    g_cond_broadcast(&job->ctx->cond);
    g_mutex_unlock(&job->ctx->lock);
    return GST_FLOW_NOT_LINKED;
}

/* The push may fail before anything asks: the next drain or submission must
 * still report that flow so upstream and event handling see it. */
static void test_drain_reports_failure_published_earlier(void)
{
    TestContext ctx;
    NvInferOverlap *overlap = make_overlap(&ctx, reject_counted_job);
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 1, FALSE)) == GST_FLOW_OK,
          "job admitted before downstream refuses it");
    CHECK(wait_for_published(&ctx, 1), "push attempted with no further input");
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_NOT_LINKED,
          "drain reports the flow of the earlier push");
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_NOT_LINKED,
          "the reported flow stays latched with nothing admitted");
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 2, FALSE)) == GST_FLOW_NOT_LINKED,
          "latched downstream flow rejects new work");
    CHECK(ctx.n_published == 1 && ctx.freed == 2, "rejected job is released, never pushed");
    clear_overlap(overlap, &ctx);
}

static gboolean fail_process_job(gpointer data, guint slot, gpointer user_data)
{
    (void)data;
    (void)slot;
    (void)user_data;
    return FALSE;
}

static void test_provider_failure_releases_pending_work(void)
{
    TestContext ctx;
    NvInferOverlap *overlap = make_overlap(&ctx, publish_job);
    nvinfer_overlap_free(overlap);
    overlap = nvinfer_overlap_new(fail_process_job, publish_job, free_job, NULL);
    CHECK(nvinfer_overlap_start(overlap), "start failing provider workers");
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 1, FALSE)) == GST_FLOW_OK,
          "admit first failing inference");
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 2, FALSE)) == GST_FLOW_ERROR,
          "provider failure propagates from oldest admitted batch");
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_ERROR,
          "drain preserves pending provider failure");
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 3, FALSE)) == GST_FLOW_ERROR,
          "provider failure rejects further work");
    CHECK(ctx.n_published == 0, "failed batches publish no incomplete metadata");
    CHECK(ctx.freed == 3 && nvinfer_overlap_inflight(overlap) == 0,
          "failed and rejected batches are released exactly once");
    clear_overlap(overlap, &ctx);
}

int main(void)
{
    gst_init(NULL, NULL);
    test_reversed_completion_preserves_order();
    test_completed_job_publishes_without_further_input();
    test_stalled_input_publishes_admitted_jobs_in_order();
    test_blocked_downstream_bounds_admission();
    test_drain_reports_failure_published_earlier();
    test_flush_wakes_blocked_admission();
    test_stop_with_occupied_slots();
    test_downstream_error_stops_admission();
    test_provider_failure_releases_pending_work();
    test_repeated_stop_allows_restart();
    if (g_fail) {
        fprintf(stderr, "%d overlap checks failed\n", g_fail);
        return 1;
    }
    printf("nvinfer overlap scheduler tests passed\n");
    return 0;
}
