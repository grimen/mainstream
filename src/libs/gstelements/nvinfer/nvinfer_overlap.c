/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "nvinfer_overlap.h"

typedef struct {
    gpointer data;
    gboolean success;
    gboolean stop;
} OverlapJob;

typedef struct {
    NvInferOverlap *overlap;
    GAsyncQueue *jobs;
    GThread *worker;
    OverlapJob *result;
    guint index;
} OverlapSlot;

struct NvInferOverlap {
    NvInferOverlapProcess process;
    NvInferOverlapPublish publish;
    NvInferOverlapFree free_job;
    gpointer user_data;
    OverlapSlot slots[NVINFER_OVERLAP_SLOTS];
    guint next_submit;
    guint next_publish;
    guint inflight;
    GThread *publisher;
    GMutex lock;
    GCond cond;
    GstFlowReturn flow;
    gboolean flushing;
    gboolean stopping;
    gboolean running;
};

static void free_job(NvInferOverlap *overlap, OverlapJob *job)
{
    if (!job)
        return;
    if (job->data && overlap->free_job)
        overlap->free_job(job->data, overlap->user_data);
    g_free(job);
}

static gpointer overlap_slot_worker(gpointer data)
{
    OverlapSlot *slot = data;
    NvInferOverlap *overlap = slot->overlap;
    for (;;) {
        OverlapJob *job = g_async_queue_pop(slot->jobs);
        if (job->stop) {
            free_job(overlap, job);
            break;
        }
        job->success = overlap->process(job->data, slot->index, overlap->user_data);
        g_mutex_lock(&overlap->lock);
        slot->result = job;
        g_cond_broadcast(&overlap->cond);
        g_mutex_unlock(&overlap->lock);
    }
    return NULL;
}

/* The only publisher. It takes results oldest first as they complete, so a
 * finished job never waits for further input and the slot workers are never
 * held by a blocked downstream. A job stays admitted until its push returns:
 * that keeps the admission bound as backpressure and lets drain mean "pushed". */
static gpointer overlap_publisher(gpointer data)
{
    NvInferOverlap *overlap = data;
    g_mutex_lock(&overlap->lock);
    for (;;) {
        while (!overlap->stopping &&
               (overlap->flushing || !overlap->slots[overlap->next_publish].result))
            g_cond_wait(&overlap->cond, &overlap->lock);
        if (overlap->stopping)
            break;
        OverlapSlot *slot = &overlap->slots[overlap->next_publish];
        OverlapJob *job = slot->result;
        slot->result = NULL;
        overlap->next_publish = (overlap->next_publish + 1) % NVINFER_OVERLAP_SLOTS;
        gboolean deliver = job->success && overlap->flow == GST_FLOW_OK;
        if (!job->success && overlap->flow == GST_FLOW_OK)
            overlap->flow = GST_FLOW_ERROR;
        g_mutex_unlock(&overlap->lock);

        GstFlowReturn flow = GST_FLOW_OK;
        if (deliver)
            flow = overlap->publish(job->data, overlap->user_data);
        free_job(overlap, job);

        g_mutex_lock(&overlap->lock);
        if (flow != GST_FLOW_OK && overlap->flow == GST_FLOW_OK)
            overlap->flow = flow;
        overlap->inflight--;
        g_cond_broadcast(&overlap->cond);
    }
    g_mutex_unlock(&overlap->lock);
    return NULL;
}

NvInferOverlap *nvinfer_overlap_new(NvInferOverlapProcess process, NvInferOverlapPublish publish,
                                    NvInferOverlapFree free_job, gpointer user_data)
{
    if (!process || !publish || !free_job)
        return NULL;
    NvInferOverlap *overlap = g_new0(NvInferOverlap, 1);
    overlap->process = process;
    overlap->publish = publish;
    overlap->free_job = free_job;
    overlap->user_data = user_data;
    overlap->flow = GST_FLOW_OK;
    overlap->flushing = TRUE;
    g_mutex_init(&overlap->lock);
    g_cond_init(&overlap->cond);
    for (guint i = 0; i < NVINFER_OVERLAP_SLOTS; i++) {
        overlap->slots[i].overlap = overlap;
        overlap->slots[i].index = i;
        overlap->slots[i].jobs = g_async_queue_new_full(NULL);
    }
    return overlap;
}

gboolean nvinfer_overlap_start(NvInferOverlap *overlap)
{
    if (!overlap)
        return FALSE;
    g_mutex_lock(&overlap->lock);
    if (overlap->running) {
        g_mutex_unlock(&overlap->lock);
        return TRUE;
    }
    overlap->flushing = FALSE;
    overlap->stopping = FALSE;
    overlap->flow = GST_FLOW_OK;
    overlap->next_submit = 0;
    overlap->next_publish = 0;
    overlap->inflight = 0;
    overlap->running = TRUE;
    for (guint i = 0; i < NVINFER_OVERLAP_SLOTS; i++) {
        gchar *name = g_strdup_printf("nvinfer-overlap-%u", i);
        overlap->slots[i].worker = g_thread_new(name, overlap_slot_worker, &overlap->slots[i]);
        g_free(name);
    }
    overlap->publisher = g_thread_new("nvinfer-overlap-pub", overlap_publisher, overlap);
    g_mutex_unlock(&overlap->lock);
    return TRUE;
}

/* Wait until at most `limit` jobs remain admitted. Returns the latched flow,
 * or FLUSHING when a flush or stop interrupted the wait. */
static GstFlowReturn wait_admitted(NvInferOverlap *overlap, guint limit)
{
    g_mutex_lock(&overlap->lock);
    while (overlap->inflight > limit && !overlap->flushing && !overlap->stopping)
        g_cond_wait(&overlap->cond, &overlap->lock);
    GstFlowReturn flow = overlap->inflight > limit ? GST_FLOW_FLUSHING : overlap->flow;
    g_mutex_unlock(&overlap->lock);
    return flow;
}

GstFlowReturn nvinfer_overlap_submit(NvInferOverlap *overlap, gpointer data)
{
    if (!overlap || !data)
        return GST_FLOW_ERROR;
    g_mutex_lock(&overlap->lock);
    if (!overlap->running || overlap->flushing || overlap->stopping) {
        g_mutex_unlock(&overlap->lock);
        overlap->free_job(data, overlap->user_data);
        return GST_FLOW_FLUSHING;
    }
    if (overlap->flow != GST_FLOW_OK) {
        GstFlowReturn flow = overlap->flow;
        g_mutex_unlock(&overlap->lock);
        overlap->free_job(data, overlap->user_data);
        return flow;
    }
    OverlapJob *job = g_new0(OverlapJob, 1);
    job->data = data;
    guint slot = overlap->next_submit;
    overlap->next_submit = (overlap->next_submit + 1) % NVINFER_OVERLAP_SLOTS;
    overlap->inflight++;
    gboolean full = overlap->inflight == NVINFER_OVERLAP_SLOTS;
    g_async_queue_push(overlap->slots[slot].jobs, job);
    g_mutex_unlock(&overlap->lock);
    return full ? wait_admitted(overlap, NVINFER_OVERLAP_SLOTS - 1) : GST_FLOW_OK;
}

GstFlowReturn nvinfer_overlap_drain(NvInferOverlap *overlap)
{
    if (!overlap)
        return GST_FLOW_ERROR;
    return wait_admitted(overlap, 0);
}

void nvinfer_overlap_flush(NvInferOverlap *overlap)
{
    if (!overlap)
        return;
    g_mutex_lock(&overlap->lock);
    overlap->flushing = TRUE;
    g_cond_broadcast(&overlap->cond);
    g_mutex_unlock(&overlap->lock);
}

void nvinfer_overlap_stop(NvInferOverlap *overlap)
{
    if (!overlap)
        return;
    g_mutex_lock(&overlap->lock);
    if (!overlap->running) {
        g_mutex_unlock(&overlap->lock);
        return;
    }
    overlap->stopping = TRUE;
    overlap->flushing = TRUE;
    g_cond_broadcast(&overlap->cond);
    g_mutex_unlock(&overlap->lock);
    /* A push in progress finishes first; nothing is published after it. */
    if (overlap->publisher)
        g_thread_join(overlap->publisher);
    overlap->publisher = NULL;

    for (guint i = 0; i < NVINFER_OVERLAP_SLOTS; i++) {
        OverlapJob *job;
        while ((job = g_async_queue_try_pop(overlap->slots[i].jobs)))
            free_job(overlap, job);
        OverlapJob *stop = g_new0(OverlapJob, 1);
        stop->stop = TRUE;
        g_async_queue_push(overlap->slots[i].jobs, stop);
    }
    for (guint i = 0; i < NVINFER_OVERLAP_SLOTS; i++) {
        if (overlap->slots[i].worker)
            g_thread_join(overlap->slots[i].worker);
        overlap->slots[i].worker = NULL;
        free_job(overlap, overlap->slots[i].result);
        overlap->slots[i].result = NULL;
    }
    g_mutex_lock(&overlap->lock);
    overlap->running = FALSE;
    overlap->stopping = FALSE;
    overlap->next_submit = 0;
    overlap->next_publish = 0;
    overlap->inflight = 0;
    overlap->flow = GST_FLOW_OK;
    g_mutex_unlock(&overlap->lock);
}

void nvinfer_overlap_free(NvInferOverlap *overlap)
{
    if (!overlap)
        return;
    nvinfer_overlap_stop(overlap);
    for (guint i = 0; i < NVINFER_OVERLAP_SLOTS; i++)
        g_async_queue_unref(overlap->slots[i].jobs);
    g_cond_clear(&overlap->cond);
    g_mutex_clear(&overlap->lock);
    g_free(overlap);
}

guint nvinfer_overlap_inflight(NvInferOverlap *overlap)
{
    if (!overlap)
        return 0;
    g_mutex_lock(&overlap->lock);
    guint count = overlap->inflight;
    g_mutex_unlock(&overlap->lock);
    return count;
}
