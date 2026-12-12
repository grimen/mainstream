/* SPDX-License-Identifier: Apache-2.0 */
/* Full N16 queues may apply backpressure, but must retire every input
 * without teardown. Count actual buffer lifetimes, not allocator RSS caches. */
#include <gst/gst.h>
#include <gst/video/video.h>
#include "gstnvstreammux.h"
#include "gstnvdsmeta.h"
#include "nvbufsurface.h"

#define SOURCES 16
#define BATCH 16
#define FRAMES 100

typedef struct {
    GMutex lock;
    GCond cond;
    gboolean gate;
    gboolean in_push;
    gboolean eos;
    guint live;
    guint peak;
    guint received[SOURCES];
    gboolean failed;
} State;

typedef struct {
    State *state;
    GstPad *pad;
    guint id;
} Producer;

static void retired(gpointer data, GstMiniObject *object)
{
    (void)object;
    State *state = data;
    g_mutex_lock(&state->lock);
    state->live--;
    g_mutex_unlock(&state->lock);
}

static gpointer produce(gpointer data)
{
    Producer *p = data;
    gchar *name = g_strdup_printf("source-%u", p->id);
    gboolean ok = gst_pad_push_event(p->pad, gst_event_new_stream_start(name));
    g_free(name);
    GstCaps *caps =
        gst_caps_from_string("video/x-raw,format=NV12,width=16,height=16,framerate=30/1");
    ok &= gst_pad_push_event(p->pad, gst_event_new_caps(caps));
    gst_caps_unref(caps);
    GstSegment segment;
    gst_segment_init(&segment, GST_FORMAT_TIME);
    ok &= gst_pad_push_event(p->pad, gst_event_new_segment(&segment));
    for (guint i = 0; i < FRAMES && ok; i++) {
        GstBuffer *buffer = gst_buffer_new_allocate(NULL, 16 * 16 * 3 / 2, NULL);
        gst_buffer_memset(buffer, 0, (guint8)p->id, gst_buffer_get_size(buffer));
        GST_BUFFER_PTS(buffer) = i * GST_SECOND / 30;
        GST_BUFFER_DURATION(buffer) = GST_SECOND / 30;
        g_mutex_lock(&p->state->lock);
        p->state->live++;
        p->state->peak = MAX(p->state->peak, p->state->live);
        g_mutex_unlock(&p->state->lock);
        gst_mini_object_weak_ref(GST_MINI_OBJECT(buffer), retired, p->state);
        ok = gst_pad_push(p->pad, buffer) == GST_FLOW_OK;
    }
    ok &= gst_pad_push_event(p->pad, gst_event_new_eos());
    g_mutex_lock(&p->state->lock);
    p->state->failed |= !ok;
    g_mutex_unlock(&p->state->lock);
    return NULL;
}

static GstFlowReturn receive(GstPad *pad, GstObject *parent, GstBuffer *buffer)
{
    (void)parent;
    State *state = gst_pad_get_element_private(pad);
    g_mutex_lock(&state->lock);
    state->in_push = TRUE;
    g_cond_broadcast(&state->cond);
    while (state->gate)
        g_cond_wait(&state->cond, &state->lock);
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buffer);
    state->failed |= !batch;
    for (NvDsMetaList *l = batch ? batch->frame_meta_list : NULL; l; l = l->next) {
        NvDsFrameMeta *frame = l->data;
        if (frame->source_id >= SOURCES)
            state->failed = TRUE;
        else {
            state->failed |= frame->frame_num < 0 ||
                             (guint)frame->frame_num != state->received[frame->source_id];
            state->received[frame->source_id]++;
        }
    }
    g_mutex_unlock(&state->lock);
    gst_buffer_unref(buffer);
    return GST_FLOW_OK;
}

static gboolean event(GstPad *pad, GstObject *parent, GstEvent *ev)
{
    (void)parent;
    State *state = gst_pad_get_element_private(pad);
    if (GST_EVENT_TYPE(ev) == GST_EVENT_EOS) {
        g_mutex_lock(&state->lock);
        state->eos = TRUE;
        g_cond_broadcast(&state->cond);
        g_mutex_unlock(&state->lock);
    }
    gst_event_unref(ev);
    return TRUE;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    gst_element_register(NULL, "nvstreammux", GST_RANK_NONE, GST_TYPE_NVSTREAMMUX);
    State state = {0};
    g_mutex_init(&state.lock);
    g_cond_init(&state.cond);
    state.gate = TRUE;
    GstElement *mux = gst_element_factory_make("nvstreammux", NULL);
    g_assert_nonnull(mux);
    g_object_set(mux, "batch-size", BATCH, "width", 16, "height", 16, "batched-push-timeout", 10000,
                 NULL);
    GstPad *sink = gst_pad_new("sink", GST_PAD_SINK);
    gst_pad_set_element_private(sink, &state);
    gst_pad_set_chain_function(sink, receive);
    gst_pad_set_event_function(sink, event);
    gst_pad_set_active(sink, TRUE);
    GstPad *src = gst_element_get_static_pad(mux, "src");
    g_assert_cmpint(gst_pad_link(src, sink), ==, GST_PAD_LINK_OK);
    Producer producers[SOURCES];
    GstPad *inputs[SOURCES];
    GThread *threads[SOURCES];
    for (guint i = 0; i < SOURCES; i++) {
        gchar *name = g_strdup_printf("sink_%u", i);
        inputs[i] = gst_element_request_pad_simple(mux, name);
        g_free(name);
        producers[i] = (Producer){&state, gst_pad_new(NULL, GST_PAD_SRC), i};
        gst_pad_set_active(producers[i].pad, TRUE);
        g_assert_cmpint(gst_pad_link(producers[i].pad, inputs[i]), ==, GST_PAD_LINK_OK);
    }
    g_assert_cmpint(gst_element_set_state(mux, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
    for (guint i = 0; i < SOURCES; i++)
        threads[i] = g_thread_new("producer", produce, &producers[i]);
    g_mutex_lock(&state.lock);
    gint64 end = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
    while (!state.in_push && g_cond_wait_until(&state.cond, &state.lock, end))
        ;
    state.failed |= !state.in_push;
    g_mutex_unlock(&state.lock);
    g_usleep(200000); /* Let producers encounter backpressure; not a speed assertion. */
    g_mutex_lock(&state.lock);
    guint parked = state.live;
    state.gate = FALSE;
    g_cond_broadcast(&state.cond);
    g_mutex_unlock(&state.lock);
    for (guint i = 0; i < SOURCES; i++)
        g_thread_join(threads[i]);
    g_mutex_lock(&state.lock);
    end = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
    while (!state.eos && g_cond_wait_until(&state.cond, &state.lock, end))
        ;
    state.failed |= !state.eos;
    g_assert_cmpuint(parked, <=, SOURCES * (BATCH + 2) + BATCH);
    g_assert_cmpuint(state.peak, <=, SOURCES * (BATCH + 2) + BATCH);
    g_assert_cmpuint(state.live, ==, 0);
    for (guint i = 0; i < SOURCES; i++)
        g_assert_cmpuint(state.received[i], ==, FRAMES);
    g_assert_false(state.failed);
    g_print("N16: parked=%u peak=%u live-before-teardown=%u delivered=%u\n", parked, state.peak,
            state.live, SOURCES * FRAMES);
    g_mutex_unlock(&state.lock);
    gst_element_set_state(mux, GST_STATE_NULL);
    for (guint i = 0; i < SOURCES; i++) {
        gst_pad_unlink(producers[i].pad, inputs[i]);
        gst_element_release_request_pad(mux, inputs[i]);
        gst_object_unref(inputs[i]);
        gst_object_unref(producers[i].pad);
    }
    gst_pad_unlink(src, sink);
    gst_object_unref(src);
    gst_object_unref(sink);
    gst_object_unref(mux);
    g_cond_clear(&state.cond);
    g_mutex_clear(&state.lock);
    return 0;
}
