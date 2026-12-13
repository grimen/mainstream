/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Contract (nvinfer_overlap.h): NVINFER_OVERLAP_SLOTS (three) slots; at most
 * that many jobs are admitted, and admitting the last blocks until the oldest
 * was published; each job is published once, oldest first, as soon as it and
 * every older job completed, without waiting for further input; publication
 * is never concurrent; flush and stop publish nothing more and release every
 * admitted job exactly once.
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
    guint done;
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
    ctx->done++;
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
    CHECK(overlap && nvinfer_overlap_start(overlap), "start overlap workers");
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

/* Bounded so a scheduler with fewer slots fails instead of hanging. */
static gboolean wait_for_active_jobs(TestContext *ctx, guint count)
{
    gint64 deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
    g_mutex_lock(&ctx->lock);
    while (ctx->active < count && g_cond_wait_until(&ctx->cond, &ctx->lock, deadline))
        ;
    gboolean reached = ctx->active >= count;
    g_mutex_unlock(&ctx->lock);
    return reached;
}

static void release_blocked(TestContext *ctx)
{
    g_mutex_lock(&ctx->lock);
    ctx->release_first = TRUE;
    g_cond_broadcast(&ctx->cond);
    g_mutex_unlock(&ctx->lock);
}

/* A submission on its own thread, so a test can assert that it blocks (or
 * that it does not) without hanging when the scheduler gets it wrong. */
typedef struct {
    NvInferOverlap *overlap;
    TestContext *ctx;
    TestJob *job;
    gboolean returned;
    GstFlowReturn flow;
    GThread *thread;
} PendingSubmit;

static gpointer pending_submit_run(gpointer data)
{
    PendingSubmit *p = data;
    GstFlowReturn flow = nvinfer_overlap_submit(p->overlap, p->job);
    g_mutex_lock(&p->ctx->lock);
    p->flow = flow;
    p->returned = TRUE;
    g_cond_broadcast(&p->ctx->cond);
    g_mutex_unlock(&p->ctx->lock);
    return NULL;
}

static void submit_pending(PendingSubmit *p, NvInferOverlap *overlap, TestContext *ctx,
                           TestJob *job)
{
    memset(p, 0, sizeof *p);
    p->overlap = overlap;
    p->ctx = ctx;
    p->job = job;
    p->thread = g_thread_new("overlap-pending-submit", pending_submit_run, p);
}

/* TRUE when the submission returned within the timeout. */
static gboolean pending_returned(PendingSubmit *p, gint64 timeout_us)
{
    gint64 deadline = g_get_monotonic_time() + timeout_us;
    g_mutex_lock(&p->ctx->lock);
    while (!p->returned && g_cond_wait_until(&p->ctx->cond, &p->ctx->lock, deadline))
        ;
    gboolean returned = p->returned;
    g_mutex_unlock(&p->ctx->lock);
    return returned;
}

static GstFlowReturn pending_join(PendingSubmit *p)
{
    g_thread_join(p->thread);
    return p->flow;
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
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_OK, "drain both jobs");
    CHECK(ctx.published[0] == 1, "oldest job publishes first");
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

/* All slots run at once: the second and third batches are admitted while
 * the first still runs, so two batches keep the device busy while a third
 * slot prepares or publishes. Admitting the job that fills the last slot
 * returns only after the oldest publication. */
static void test_three_slots_execute_concurrently(void)
{
    TestContext ctx;
    NvInferOverlap *overlap = make_overlap(&ctx, publish_job);
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 1, TRUE)) == GST_FLOW_OK,
          "first blocking job admitted");
    wait_for_active_job(&ctx);
    PendingSubmit second, third;
    submit_pending(&second, overlap, &ctx, new_job(&ctx, 2, TRUE));
    CHECK(pending_returned(&second, 5 * G_TIME_SPAN_SECOND),
          "second submission returns while the first job still runs");
    submit_pending(&third, overlap, &ctx, new_job(&ctx, 3, TRUE));
    CHECK(wait_for_active_jobs(&ctx, 3), "three slots execute concurrently");
    CHECK(!pending_returned(&third, G_TIME_SPAN_SECOND / 5),
          "filling the last slot waits for the oldest publication");
    CHECK(nvinfer_overlap_inflight(overlap) == 3, "three jobs admitted");
    g_mutex_lock(&ctx.lock);
    CHECK(ctx.n_published == 0, "nothing publishes before the oldest job completes");
    g_mutex_unlock(&ctx.lock);
    release_blocked(&ctx);
    CHECK(pending_join(&second) == GST_FLOW_OK && pending_join(&third) == GST_FLOW_OK,
          "admitted submissions succeed");
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_OK, "drain all jobs");
    CHECK(ctx.n_published == 3 && ctx.published[0] == 1 && ctx.published[1] == 2 &&
              ctx.published[2] == 3,
          "publication keeps input order");
    CHECK(ctx.max_active == 3, "no more than three slots execute");
    CHECK(ctx.max_publishing == 1, "publication is never concurrent");
    CHECK(ctx.freed == 3, "every job released once");
    clear_overlap(overlap, &ctx);
}

/* A buffer still being pushed downstream stays admitted: a blocked downstream
 * applies backpressure at three admitted jobs and loses none. */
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
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 2, FALSE)) == GST_FLOW_OK,
          "second job admitted behind the blocked downstream");
    PendingSubmit third;
    submit_pending(&third, overlap, &ctx, new_job(&ctx, 3, FALSE));
    g_mutex_lock(&ctx.lock);
    while (ctx.done < 3)
        g_cond_wait(&ctx.cond, &ctx.lock);
    g_mutex_unlock(&ctx.lock);
    CHECK(!pending_returned(&third, G_TIME_SPAN_SECOND / 5),
          "third admission waits for the blocked downstream");
    g_mutex_lock(&ctx.lock);
    CHECK(ctx.n_published == 1, "later jobs are not pushed past the blocked one");
    ctx.hold_publish = FALSE;
    g_cond_broadcast(&ctx.cond);
    g_mutex_unlock(&ctx.lock);
    CHECK(pending_join(&third) == GST_FLOW_OK,
          "admission resumes when downstream accepts the buffer");
    CHECK(wait_for_published(&ctx, 3), "every job publishes after the first");
    CHECK(ctx.published[0] == 1 && ctx.published[1] == 2 && ctx.published[2] == 3,
          "backpressure keeps input order");
    CHECK(ctx.max_publishing == 1, "publication is never concurrent");
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_OK && ctx.freed == 3,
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
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 2, TRUE)) == GST_FLOW_OK,
          "second blocking job admitted before flush");
    PendingSubmit third;
    submit_pending(&third, overlap, &ctx, new_job(&ctx, 3, TRUE));
    CHECK(wait_for_active_jobs(&ctx, 3), "all slots occupied before flush");
    CHECK(!pending_returned(&third, G_TIME_SPAN_SECOND / 5), "third admission blocks");
    nvinfer_overlap_flush(overlap);
    CHECK(pending_join(&third) == GST_FLOW_FLUSHING, "flush wakes blocked admission");
    release_blocked(&ctx);
    nvinfer_overlap_stop(overlap);
    CHECK(ctx.n_published == 0, "flush publishes no pending buffer");
    CHECK(ctx.freed == 3, "flush and stop release every job once");
    clear_overlap(overlap, &ctx);
}

static void test_stop_with_occupied_slots(void)
{
    TestContext ctx;
    NvInferOverlap *overlap = make_overlap(&ctx, publish_job);
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 1, TRUE)) == GST_FLOW_OK,
          "blocking job admitted");
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 2, TRUE)) == GST_FLOW_OK,
          "second blocking job admitted");
    PendingSubmit third;
    submit_pending(&third, overlap, &ctx, new_job(&ctx, 3, TRUE));
    CHECK(wait_for_active_jobs(&ctx, 3), "all slots occupied before stop");
    CHECK(!pending_returned(&third, G_TIME_SPAN_SECOND / 5), "third admission blocks");
    GThread *stop = g_thread_new("overlap-stop", stop_overlap, overlap);
    CHECK(pending_join(&third) == GST_FLOW_FLUSHING,
          "stop wakes admission before the blocked provider is released");
    release_blocked(&ctx);
    g_thread_join(stop);
    CHECK(ctx.n_published == 0, "stop publishes no partial metadata");
    CHECK(ctx.freed == 3, "stop releases every occupied slot");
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
    CHECK(nvinfer_overlap_drain(overlap) == GST_FLOW_ERROR,
          "provider failure propagates from oldest admitted batch");
    CHECK(nvinfer_overlap_submit(overlap, new_job(&ctx, 2, FALSE)) == GST_FLOW_ERROR,
          "latched provider failure rejects the next batch");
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
    test_three_slots_execute_concurrently();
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
