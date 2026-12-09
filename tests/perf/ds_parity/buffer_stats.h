/* SPDX-License-Identifier: Apache-2.0 */
/* Test-only observation of public GstBuffer lifetimes. No strong references. */
#ifndef PARITY_BUFFER_STATS_H
#define PARITY_BUFFER_STATS_H
#include <gst/gst.h>
#include <stdio.h>
#include <string.h>

enum { BUFFER_TOTAL, BUFFER_SOURCE, BUFFER_MUX, BUFFER_INFER, BUFFER_SINK, BUFFER_KINDS };
enum {
    BUFFER_STAGE_SOURCE = 1u,
    BUFFER_STAGE_MUX = 2u,
    BUFFER_STAGE_INFER = 4u,
    BUFFER_STAGE_SINK = 8u
};
typedef struct BufferCounts {
    guint64 created, released, live, peak, observations;
    guint64 pooled_observations, private_observations;
} BufferCounts;
typedef struct BufferSnapshot {
    BufferCounts counts[BUFFER_KINDS];
    guint64 errors;
} BufferSnapshot;
typedef struct BufferStats {
    GMutex mutex;
    BufferSnapshot value;
} BufferStats;
typedef struct BufferRegistration {
    BufferStats *stats;
    unsigned stages;
} BufferRegistration;
G_LOCK_DEFINE_STATIC(parity_buffer_registration);
static inline void buffer_stats_init(BufferStats *stats)
{
    memset(stats, 0, sizeof *stats);
    g_mutex_init(&stats->mutex);
}
static inline void buffer_count_created(BufferCounts *count)
{
    count->created++;
    count->live++;
    count->peak = MAX(count->peak, count->live);
}
static inline void buffer_count_observed(BufferCounts *count, gboolean pooled)
{
    count->observations++;
    count->pooled_observations += pooled;
    count->private_observations += !pooled;
}
static inline void buffer_count_released(BufferStats *stats, unsigned kind)
{
    BufferCounts *count = &stats->value.counts[kind];
    if (!count->live) {
        stats->value.errors++;
        return;
    }
    count->released++;
    count->live--;
}
static inline void buffer_registration_free(gpointer data)
{
    BufferRegistration *registration = data;
    BufferStats *stats = registration->stats;
    g_mutex_lock(&stats->mutex);
    buffer_count_released(stats, BUFFER_TOTAL);
    for (unsigned kind = 1; kind < BUFFER_KINDS; kind++)
        if (registration->stages & (1u << (kind - 1)))
            buffer_count_released(stats, kind);
    g_mutex_unlock(&stats->mutex);
    g_free(registration);
}
/* Caller already owns a live reference. Registration itself never refs the
 * buffer. One process-level session must outlive its observed buffers. */
static inline void buffer_stats_note(BufferStats *stats, GstBuffer *buffer, unsigned stages)
{
    if (!buffer || !GST_IS_BUFFER(buffer) || !stages || (stages & ~15u)) {
        g_mutex_lock(&stats->mutex);
        stats->value.errors++;
        g_mutex_unlock(&stats->mutex);
        return;
    }
    GQuark key = g_quark_from_static_string("mainstream-perf-buffer-lifetime");
    G_LOCK(parity_buffer_registration);
    BufferRegistration *registration = gst_mini_object_get_qdata(GST_MINI_OBJECT(buffer), key);
    if (!registration) {
        registration = g_try_new0(BufferRegistration, 1);
        if (registration) {
            registration->stats = stats;
            g_mutex_lock(&stats->mutex);
            buffer_count_created(&stats->value.counts[BUFFER_TOTAL]);
            g_mutex_unlock(&stats->mutex);
            gst_mini_object_set_qdata(GST_MINI_OBJECT(buffer), key, registration,
                                      buffer_registration_free);
        }
    }
    G_UNLOCK(parity_buffer_registration);
    g_mutex_lock(&stats->mutex);
    if (!registration || registration->stats != stats) {
        stats->value.errors++;
    }
    else {
        /* GstBuffer.pool is a public COW field. The caller's live reference
         * keeps its pool association stable for this borrowed observation. */
        gboolean pooled = buffer->pool != NULL;
        buffer_count_observed(&stats->value.counts[BUFFER_TOTAL], pooled);
        for (unsigned kind = 1; kind < BUFFER_KINDS; kind++)
            if (stages & (1u << (kind - 1)))
                buffer_count_observed(&stats->value.counts[kind], pooled);
        unsigned added = stages & ~registration->stages;
        registration->stages |= stages;
        for (unsigned kind = 1; kind < BUFFER_KINDS; kind++)
            if (added & (1u << (kind - 1)))
                buffer_count_created(&stats->value.counts[kind]);
    }
    g_mutex_unlock(&stats->mutex);
}
static inline BufferSnapshot buffer_stats_snapshot(BufferStats *stats)
{
    g_mutex_lock(&stats->mutex);
    BufferSnapshot snapshot = stats->value;
    g_mutex_unlock(&stats->mutex);
    return snapshot;
}
static inline gboolean buffer_stats_clear(BufferStats *stats)
{
    if (buffer_stats_snapshot(stats).counts[BUFFER_TOTAL].live)
        return FALSE;
    g_mutex_clear(&stats->mutex);
    return TRUE;
}
static inline void buffer_stats_emit(BufferStats *stats, FILE *stream, gboolean final)
{
    static const char *names[] = {"total", "source", "mux", "infer", "sink"};
    BufferSnapshot snapshot = buffer_stats_snapshot(stats);
    fprintf(stream,
            "BUFFER_STATS {\"monotonic_us\":%" G_GINT64_FORMAT
            ",\"final\":%s,\"errors\":%" G_GUINT64_FORMAT ",\"counts\":{",
            g_get_monotonic_time(), final ? "true" : "false", snapshot.errors);
    for (unsigned kind = 0; kind < BUFFER_KINDS; kind++) {
        BufferCounts *count = &snapshot.counts[kind];
        fprintf(stream,
                "%s\"%s\":{\"created\":%" G_GUINT64_FORMAT ",\"released\":%" G_GUINT64_FORMAT
                ",\"live\":%" G_GUINT64_FORMAT ",\"peak\":%" G_GUINT64_FORMAT
                ",\"observations\":%" G_GUINT64_FORMAT ",\"pooled_observations\":%" G_GUINT64_FORMAT
                ",\"private_observations\":%" G_GUINT64_FORMAT "}",
                kind ? "," : "", names[kind], count->created, count->released, count->live,
                count->peak, count->observations, count->pooled_observations,
                count->private_observations);
    }
    fprintf(stream, "}}\n");
    fflush(stream);
}
#endif
