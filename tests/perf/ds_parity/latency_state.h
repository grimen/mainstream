/* SPDX-License-Identifier: Apache-2.0 */
/* Caller serializes access. Failed/missing observations never become valid data. */
#ifndef DS_PARITY_LATENCY_STATE_H
#define DS_PARITY_LATENCY_STATE_H
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define LATENCY_MAX_SOURCES 16
#define LATENCY_PENDING_PER_SOURCE 1024
#define LATENCY_MAX_RECORDS 2000000

typedef struct {
    uint64_t pts;
    int64_t started_us;
    int active, measured;
} LatencyPending;

typedef struct {
    uint64_t offered, emitted, measured_offered, measured_emitted;
    unsigned next;
    LatencyPending pending[LATENCY_PENDING_PER_SOURCE];
} LatencySource;

typedef struct {
    uint64_t pts;
    int64_t started_us, ended_us;
    unsigned source;
} LatencyRecord;

typedef struct {
    unsigned source_count;
    size_t record_count, record_capacity, pending_count;
    uint64_t errors;
    LatencySource *sources;
    LatencyRecord *records;
} LatencyState;

static inline void latency_destroy(LatencyState *state)
{
    free(state->sources);
    free(state->records);
    memset(state, 0, sizeof *state);
}

static inline int latency_init(LatencyState *state, unsigned sources, size_t records)
{
    memset(state, 0, sizeof *state);
    if (!sources || sources > LATENCY_MAX_SOURCES || !records || records > LATENCY_MAX_RECORDS)
        return 0;
    state->sources = calloc(sources, sizeof *state->sources);
    state->records = calloc(records, sizeof *state->records);
    if (!state->sources || !state->records) {
        latency_destroy(state);
        return 0;
    }
    state->source_count = sources;
    state->record_capacity = records;
    return 1;
}

static inline int latency_offer(LatencyState *state, unsigned source, uint64_t pts,
                                int64_t started_us, int measured)
{
    if (source >= state->source_count || pts == UINT64_MAX || started_us < 0) {
        state->errors++;
        return 0;
    }
    LatencySource *s = &state->sources[source];
    for (unsigned i = 0; i < LATENCY_PENDING_PER_SOURCE; i++) {
        if (s->pending[i].active && s->pending[i].pts == pts) {
            state->errors++;
            return 0;
        }
    }
    for (unsigned n = 0; n < LATENCY_PENDING_PER_SOURCE; n++) {
        unsigned i = (s->next + n) % LATENCY_PENDING_PER_SOURCE;
        if (!s->pending[i].active) {
            s->pending[i] = (LatencyPending){
                .pts = pts, .started_us = started_us, .active = 1, .measured = measured != 0};
            s->next = (i + 1) % LATENCY_PENDING_PER_SOURCE;
            s->offered++;
            s->measured_offered += measured != 0;
            state->pending_count++;
            return 1;
        }
    }
    state->errors++;
    return 0;
}

static inline int latency_emit(LatencyState *state, unsigned source, uint64_t pts, int64_t ended_us)
{
    if (source >= state->source_count) {
        state->errors++;
        return 0;
    }
    LatencySource *s = &state->sources[source];
    for (unsigned i = 0; i < LATENCY_PENDING_PER_SOURCE; i++) {
        LatencyPending *pending = &s->pending[i];
        if (!pending->active || pending->pts != pts)
            continue;
        pending->active = 0;
        state->pending_count--;
        s->emitted++;
        s->measured_emitted += pending->measured;
        if (ended_us < pending->started_us ||
            (pending->measured && state->record_count == state->record_capacity)) {
            state->errors++;
            return 0;
        }
        if (pending->measured)
            state->records[state->record_count++] =
                (LatencyRecord){.pts = pts,
                                .started_us = pending->started_us,
                                .ended_us = ended_us,
                                .source = source};
        return 1;
    }
    state->errors++;
    return 0;
}

static inline int latency_restart(LatencyState *state)
{
    if (state->pending_count)
        state->errors++;
    return !state->errors;
}

/* Throughput observations have no source timestamp; never synthesize latency. */
static inline int latency_observe_unpaced(LatencyState *state, unsigned source, uint64_t pts,
                                          int64_t ended_us, int measured)
{
    if (source >= state->source_count || ended_us < 0 ||
        (measured && state->record_count == state->record_capacity)) {
        state->errors++;
        return 0;
    }
    LatencySource *s = &state->sources[source];
    s->emitted++;
    s->measured_emitted += measured != 0;
    if (measured)
        state->records[state->record_count++] =
            (LatencyRecord){.pts = pts, .started_us = -1, .ended_us = ended_us, .source = source};
    return 1;
}

static inline int latency_complete(const LatencyState *state)
{
    if (state->errors || state->pending_count || !state->record_count)
        return 0;
    for (unsigned i = 0; i < state->source_count; i++) {
        if (!state->sources[i].measured_emitted ||
            state->sources[i].measured_emitted != state->sources[i].measured_offered)
            return 0;
    }
    return 1;
}

static inline int latency_record_compare(const void *left, const void *right)
{
    const LatencyRecord *a = left, *b = right;
    int64_t av = a->ended_us - a->started_us, bv = b->ended_us - b->started_us;
    return (av > bv) - (av < bv);
}

/* Nearest-rank percentile in microseconds, including every measured completion.
 * Sorting retains source/PTS/start/end identity in each record. */
static inline double latency_percentile(LatencyState *state, double quantile)
{
    if (!state->record_count || !isfinite(quantile) || quantile <= 0 || quantile > 1)
        return NAN;
    for (size_t i = 0; i < state->record_count; i++)
        if (state->records[i].started_us < 0)
            return NAN;
    qsort(state->records, state->record_count, sizeof *state->records, latency_record_compare);
    size_t index = (size_t)ceil(quantile * (double)state->record_count) - 1;
    const LatencyRecord *r = &state->records[index];
    return (double)(r->ended_us - r->started_us);
}
#endif
