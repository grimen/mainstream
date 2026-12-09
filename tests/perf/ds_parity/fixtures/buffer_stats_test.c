/* SPDX-License-Identifier: Apache-2.0 */
/* Public GstBuffer ownership and pool contracts; no GPU or SDK dependency. */
#include <gst/gst.h>
#include "../buffer_stats.h"

static void test_references(void)
{
    BufferStats stats;
    buffer_stats_init(&stats);
    GstBuffer *buffer = gst_buffer_new();
    gst_buffer_ref(buffer);
    buffer_stats_note(&stats, buffer, BUFFER_STAGE_SOURCE);
    buffer_stats_note(&stats, buffer, BUFFER_STAGE_MUX | BUFFER_STAGE_INFER | BUFFER_STAGE_SINK);
    buffer_stats_note(&stats, buffer, BUFFER_STAGE_SOURCE | BUFFER_STAGE_INFER);
    g_assert_cmpint(GST_MINI_OBJECT_REFCOUNT_VALUE(buffer), ==, 2);
    BufferSnapshot snapshot = buffer_stats_snapshot(&stats);
    for (unsigned i = 0; i < BUFFER_KINDS; i++) {
        g_assert_cmpuint(snapshot.counts[i].created, ==, 1);
        g_assert_cmpuint(snapshot.counts[i].live, ==, 1);
        g_assert_cmpuint(snapshot.counts[i].peak, ==, 1);
    }
    gst_buffer_unref(buffer);
    snapshot = buffer_stats_snapshot(&stats);
    g_assert_cmpuint(snapshot.counts[BUFFER_TOTAL].live, ==, 1);
    g_assert_false(buffer_stats_clear(&stats));
    gst_buffer_unref(buffer);
    snapshot = buffer_stats_snapshot(&stats);
    for (unsigned i = 0; i < BUFFER_KINDS; i++) {
        g_assert_cmpuint(snapshot.counts[i].released, ==, 1);
        g_assert_cmpuint(snapshot.counts[i].live, ==, 0);
    }
    g_assert_cmpuint(snapshot.errors, ==, 0);
    g_assert_cmpuint(snapshot.counts[BUFFER_TOTAL].pooled_observations, ==, 0);
    g_assert_cmpuint(snapshot.counts[BUFFER_TOTAL].private_observations, ==, 3);
    g_assert_true(buffer_stats_clear(&stats));
}
static void test_pool_reuse(void)
{
    BufferStats stats;
    buffer_stats_init(&stats);
    GstBufferPool *pool = gst_buffer_pool_new();
    GstStructure *config = gst_buffer_pool_get_config(pool);
    gst_buffer_pool_config_set_params(config, NULL, 64, 2, 2);
    g_assert_true(gst_buffer_pool_set_config(pool, config));
    g_assert_true(gst_buffer_pool_set_active(pool, TRUE));
    for (unsigned iteration = 0; iteration < 100; iteration++) {
        GstBuffer *a = NULL, *b = NULL, *blocked = NULL;
        g_assert_cmpint(gst_buffer_pool_acquire_buffer(pool, &a, NULL), ==, GST_FLOW_OK);
        g_assert_cmpint(gst_buffer_pool_acquire_buffer(pool, &b, NULL), ==, GST_FLOW_OK);
        buffer_stats_note(&stats, a, BUFFER_STAGE_SOURCE | BUFFER_STAGE_MUX);
        buffer_stats_note(&stats, b, BUFFER_STAGE_SOURCE | BUFFER_STAGE_MUX);
        GstBufferPoolAcquireParams params = {0};
        params.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT;
        g_assert_cmpint(gst_buffer_pool_acquire_buffer(pool, &blocked, &params), ==, GST_FLOW_EOS);
        g_assert_null(blocked);
        gst_buffer_unref(a);
        gst_buffer_unref(b);
    }
    BufferSnapshot snapshot = buffer_stats_snapshot(&stats);
    g_assert_cmpuint(snapshot.counts[BUFFER_TOTAL].created, ==, 2);
    g_assert_cmpuint(snapshot.counts[BUFFER_TOTAL].peak, ==, 2);
    g_assert_cmpuint(snapshot.counts[BUFFER_TOTAL].observations, ==, 200);
    g_assert_cmpuint(snapshot.counts[BUFFER_MUX].pooled_observations, ==, 200);
    g_assert_cmpuint(snapshot.counts[BUFFER_MUX].private_observations, ==, 0);
    GstBuffer *fallback = gst_buffer_new_allocate(NULL, 64, NULL);
    buffer_stats_note(&stats, fallback, BUFFER_STAGE_MUX);
    gst_buffer_unref(fallback);
    snapshot = buffer_stats_snapshot(&stats);
    g_assert_cmpuint(snapshot.counts[BUFFER_MUX].pooled_observations, ==, 200);
    g_assert_cmpuint(snapshot.counts[BUFFER_MUX].private_observations, ==, 1);
    g_assert_true(gst_buffer_pool_set_active(pool, FALSE));
    GstBuffer *inactive = NULL;
    g_assert_cmpint(gst_buffer_pool_acquire_buffer(pool, &inactive, NULL), ==, GST_FLOW_FLUSHING);
    g_assert_null(inactive);
    gst_object_unref(pool);
    snapshot = buffer_stats_snapshot(&stats);
    g_assert_cmpuint(snapshot.counts[BUFFER_TOTAL].live, ==, 0);
    g_assert_cmpuint(snapshot.counts[BUFFER_TOTAL].released, ==, 3);
    g_assert_true(buffer_stats_clear(&stats));
}
typedef struct ThreadData {
    BufferStats *stats;
    GstBuffer *buffer;
} ThreadData;
static gpointer add_stages(gpointer data)
{
    ThreadData *thread = data;
    for (unsigned i = 0; i < 10000; i++)
        buffer_stats_note(thread->stats, thread->buffer,
                          BUFFER_STAGE_MUX | BUFFER_STAGE_INFER | BUFFER_STAGE_SINK);
    gst_buffer_unref(thread->buffer);
    return NULL;
}
static void test_shared_buffer(void)
{
    BufferStats stats;
    buffer_stats_init(&stats);
    GstBuffer *buffer = gst_buffer_new();
    buffer_stats_note(&stats, buffer, BUFFER_STAGE_SOURCE);
    GThread *threads[4];
    ThreadData data[4];
    for (unsigned i = 0; i < 4; i++) {
        data[i] = (ThreadData){&stats, gst_buffer_ref(buffer)};
        threads[i] = g_thread_new("stages", add_stages, &data[i]);
    }
    for (unsigned i = 0; i < 4; i++)
        g_thread_join(threads[i]);
    gst_buffer_unref(buffer);
    BufferSnapshot snapshot = buffer_stats_snapshot(&stats);
    for (unsigned i = 0; i < BUFFER_KINDS; i++) {
        g_assert_cmpuint(snapshot.counts[i].created, ==, 1);
        g_assert_cmpuint(snapshot.counts[i].released, ==, 1);
        g_assert_cmpuint(snapshot.counts[i].live, ==, 0);
    }
    g_assert_cmpuint(snapshot.errors, ==, 0);
    g_assert_cmpuint(snapshot.counts[BUFFER_TOTAL].private_observations, ==, 40001);
    g_assert_true(buffer_stats_clear(&stats));
}
int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    test_references();
    test_pool_reuse();
    test_shared_buffer();
    g_print("buffer ownership, pool reuse and concurrent stage observations pass\n");
    return 0;
}
