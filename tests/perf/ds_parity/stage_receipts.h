/* SPDX-License-Identifier: Apache-2.0 */
/* Finite EOS diagnostics; borrowed public metadata, no retained buffers. */
#ifndef PARITY_STAGE_RECEIPTS_H
#define PARITY_STAGE_RECEIPTS_H
#include "gstnvdsmeta.h"
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>
#define RECEIPT_STAGES 6
#define RECEIPT_SOURCES 16
static const char *receipt_names[] = {"source", "decode", "convert", "mux", "infer", "sink"};
typedef struct StageCount {
    guint64 buffers, frames, per_source[RECEIPT_SOURCES], batch_histogram[RECEIPT_SOURCES];
} StageCount;
typedef struct StageReceipts {
    GMutex lock;
    unsigned sources, capacity;
    guint64 errors, expected_provider_calls;
    StageCount stage[RECEIPT_STAGES];
} StageReceipts;
static inline gboolean stage_receipts_init(StageReceipts *r, unsigned sources, unsigned capacity)
{
    memset(r, 0, sizeof *r);
    g_mutex_init(&r->lock);
    r->sources = sources;
    r->capacity = capacity;
    return sources && sources <= RECEIPT_SOURCES && capacity && capacity <= RECEIPT_SOURCES;
}
static inline void stage_receipts_frame(StageReceipts *r, unsigned stage, unsigned source,
                                        GstBuffer *buffer)
{
    g_mutex_lock(&r->lock);
    if (stage >= 3 || source >= r->sources || !buffer || !GST_IS_BUFFER(buffer))
        r->errors++;
    else {
        StageCount *count = &r->stage[stage];
        count->buffers++;
        count->frames++;
        count->per_source[source]++;
        count->batch_histogram[0]++;
    }
    g_mutex_unlock(&r->lock);
}
static inline void stage_receipts_batch(StageReceipts *r, unsigned stage,
                                        const NvDsBatchMeta *batch)
{
    g_mutex_lock(&r->lock);
    if (stage < 3 || stage >= RECEIPT_STAGES || !batch) {
        r->errors++;
        g_mutex_unlock(&r->lock);
        return;
    }
    StageCount *count = &r->stage[stage];
    count->buffers++;
    unsigned frames = 0;
    for (NvDsFrameMetaList *item = batch->frame_meta_list; item; item = item->next) {
        if (++frames > RECEIPT_SOURCES) {
            r->errors++;
            break;
        }
        NvDsFrameMeta *frame = item->data;
        if (!frame || frame->source_id >= r->sources)
            r->errors++;
        else
            count->per_source[frame->source_id]++;
    }
    count->frames += frames;
    if (!frames || frames > RECEIPT_SOURCES || frames != batch->num_frames_in_batch)
        r->errors++;
    else {
        count->batch_histogram[frames - 1]++;
        if (stage == 3 && r->capacity)
            r->expected_provider_calls += (frames + r->capacity - 1) / r->capacity;
    }
    g_mutex_unlock(&r->lock);
}
static inline void stage_receipts_emit(StageReceipts *r, FILE *out, gboolean eos, guint64 objects,
                                       guint64 payloads)
{
    g_mutex_lock(&r->lock);
    gboolean valid = eos && !r->errors && r->stage[0].frames;
    for (unsigned stage = 1; stage < RECEIPT_STAGES; stage++)
        valid = valid && r->stage[stage].frames == r->stage[0].frames;
    fprintf(out,
            "STAGE_RECEIPTS {\"status\":\"%s\",\"eos\":%s,\"errors\":%" G_GUINT64_FORMAT
            ",\"sources\":%u,\"capacity\":%u,\"expected_provider_calls\":%" G_GUINT64_FORMAT
            ",\"objects\":%" G_GUINT64_FORMAT ",\"payloads\":%" G_GUINT64_FORMAT ",\"stages\":{",
            valid ? "complete" : "incomplete", eos ? "true" : "false", r->errors, r->sources,
            r->capacity, r->expected_provider_calls, objects, payloads);
    for (unsigned stage = 0; stage < RECEIPT_STAGES; stage++) {
        StageCount *count = &r->stage[stage];
        fprintf(out,
                "%s\"%s\":{\"buffers\":%" G_GUINT64_FORMAT ",\"frames\":%" G_GUINT64_FORMAT
                ",\"per_source\":[",
                stage ? "," : "", receipt_names[stage], count->buffers, count->frames);
        for (unsigned source = 0; source < r->sources; source++)
            fprintf(out, "%s%" G_GUINT64_FORMAT, source ? "," : "", count->per_source[source]);
        fputs("],\"batch_histogram\":[", out);
        for (unsigned size = 0; size < RECEIPT_SOURCES; size++)
            fprintf(out, "%s%" G_GUINT64_FORMAT, size ? "," : "", count->batch_histogram[size]);
        fputs("]}", out);
    }
    fputs("}}\n", out);
    g_mutex_unlock(&r->lock);
}
#endif
