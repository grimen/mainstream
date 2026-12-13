/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVINFER_OVERLAP_H
#define NVINFER_OVERLAP_H

#include <gst/gst.h>

G_BEGIN_DECLS

/*
 * Ordered overlap scheduler with NVINFER_OVERLAP_SLOTS slots.
 *
 * process() runs on one of the slot threads (slot 0 .. NVINFER_OVERLAP_SLOTS-1),
 * at most one job per slot; jobs take the slots in submission order.
 * publish() runs on a dedicated publisher thread, never concurrently, oldest
 * job first, as soon as that job and every older one finished: a finished job
 * does not wait for further input, a drain, or an event. free() runs exactly
 * once for every job handed to submit, after publish() when the job was
 * published.
 *
 * At most NVINFER_OVERLAP_SLOTS jobs are admitted. A job stays admitted until
 * its publish() returned, so a blocked downstream holds admission.
 *
 * A failed process() or a non-OK publish() flow is latched: later jobs are
 * released unpublished, and submit and drain return that flow until stop.
 */
/* Three slots keep two batches executing on the device while the third
 * prepares or publishes; with two, one batch often ran alone. */
#define NVINFER_OVERLAP_SLOTS 3u

typedef struct NvInferOverlap NvInferOverlap;
typedef gboolean (*NvInferOverlapProcess)(gpointer job, guint slot, gpointer user_data);
typedef GstFlowReturn (*NvInferOverlapPublish)(gpointer job, gpointer user_data);
typedef void (*NvInferOverlapFree)(gpointer job, gpointer user_data);

NvInferOverlap *nvinfer_overlap_new(NvInferOverlapProcess process, NvInferOverlapPublish publish,
                                    NvInferOverlapFree free_job, gpointer user_data);
gboolean nvinfer_overlap_start(NvInferOverlap *overlap);
/* Takes ownership of job on every path. Admitting the job that fills the last
 * slot blocks until the oldest one was published or released. */
GstFlowReturn nvinfer_overlap_submit(NvInferOverlap *overlap, gpointer job);
/* Blocks until every admitted job was published or released. Returns the
 * latched flow, or FLUSHING when interrupted by flush or stop. */
GstFlowReturn nvinfer_overlap_drain(NvInferOverlap *overlap);
/* Wakes blocked submit/drain calls and publishes nothing further until
 * stop and start. */
void nvinfer_overlap_flush(NvInferOverlap *overlap);
/* Waits for a publish() in progress, joins all threads, releases unpublished
 * jobs and clears the latched flow. Idempotent. */
void nvinfer_overlap_stop(NvInferOverlap *overlap);
void nvinfer_overlap_free(NvInferOverlap *overlap);
guint nvinfer_overlap_inflight(NvInferOverlap *overlap);

G_END_DECLS

#endif
