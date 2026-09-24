/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Contract: a mux source's EOS/release reaches nvtracker after its last frame,
 * freeing only its dynamic NvMOT slot for the next source. */
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <string.h>

#include "gst-nvevent.h"
#include "gstnvdsmeta.h"
#include "gstnvstreammux.h"
#include "gstnvtracker.h"

#ifndef NVMOT_MOCK_SO
#define NVMOT_MOCK_SO ""
#endif

#define NSOURCES 4
#define WIDTH 64
#define HEIGHT 64

static int failures;
#define CHECK(condition, message)                                                                  \
    do {                                                                                            \
        if (!(condition)) {                                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, message);                    \
            failures++;                                                                             \
        }                                                                                           \
    } while (0)

typedef struct {
    GMutex lock;
    GCond cond;
    guint frames[NSOURCES];
    guint64 ids[NSOURCES];
    guint stream_eos[NSOURCES];
    guint pad_deleted[NSOURCES];
} Receiver;

typedef struct {
    GstPad *src;
    GstPad *sink;
} Input;

static GstPadProbeReturn add_object(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)data;
    GstBuffer *buf = GST_PAD_PROBE_INFO_BUFFER(info);
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    for (NvDsFrameMetaList *l = batch ? batch->frame_meta_list : NULL; l; l = l->next) {
        NvDsFrameMeta *frame = l->data;
        NvDsObjectMeta *obj = nvds_acquire_obj_meta_from_pool(batch);
        obj->class_id = 0;
        obj->rect_params.left = obj->rect_params.top = 8.f;
        obj->rect_params.width = obj->rect_params.height = 16.f;
        frame->bInferDone = TRUE;
        nvds_add_obj_meta_to_frame(frame, obj, NULL);
    }
    return GST_PAD_PROBE_OK;
}

static GstFlowReturn receive_buffer(GstPad *pad, GstObject *parent, GstBuffer *buf)
{
    (void)parent;
    Receiver *r = gst_pad_get_element_private(pad);
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    g_mutex_lock(&r->lock);
    for (NvDsFrameMetaList *l = batch ? batch->frame_meta_list : NULL; l; l = l->next) {
        NvDsFrameMeta *frame = l->data;
        guint index = frame->pad_index;
        if (index < NSOURCES) {
            NvDsObjectMeta *obj = frame->obj_meta_list ? frame->obj_meta_list->data : NULL;
            r->frames[index]++;
            r->ids[index] = obj ? obj->object_id : UNTRACKED_OBJECT_ID;
        }
    }
    g_cond_broadcast(&r->cond);
    g_mutex_unlock(&r->lock);
    gst_buffer_unref(buf);
    return GST_FLOW_OK;
}

static gboolean receive_event(GstPad *pad, GstObject *parent, GstEvent *event)
{
    (void)parent;
    Receiver *r = gst_pad_get_element_private(pad);
    GstEventType kind = GST_EVENT_TYPE(event);
    if ((guint)kind == (guint)GST_NVEVENT_STREAM_EOS ||
        (guint)kind == (guint)GST_NVEVENT_PAD_DELETED) {
        const GstStructure *s = gst_event_get_structure(event);
        guint index = NSOURCES;
        if (s && gst_structure_get_uint(s, "source-id", &index) && index < NSOURCES) {
            g_mutex_lock(&r->lock);
            if ((guint)kind == (guint)GST_NVEVENT_STREAM_EOS)
                r->stream_eos[index]++;
            else
                r->pad_deleted[index]++;
            g_cond_broadcast(&r->cond);
            g_mutex_unlock(&r->lock);
        }
    }
    gst_event_unref(event);
    return TRUE;
}

static gboolean wait_count(Receiver *r, guint index, guint wanted, guint which)
{
    gint64 deadline = g_get_monotonic_time() + 3 * G_TIME_SPAN_SECOND;
    gboolean ready = FALSE;
    g_mutex_lock(&r->lock);
    for (;;) {
        guint count = which == 0 ? r->frames[index]
                      : which == 1 ? r->stream_eos[index]
                                   : r->pad_deleted[index];
        if (count >= wanted) {
            ready = TRUE;
            break;
        }
        if (!g_cond_wait_until(&r->cond, &r->lock, deadline))
            break;
    }
    g_mutex_unlock(&r->lock);
    return ready;
}

static Input connect_input(GstElement *mux, guint index)
{
    Input in = {0};
    gchar *name = g_strdup_printf("sink_%u", index);
    in.sink = gst_element_request_pad_simple(mux, name);
    g_free(name);
    in.src = gst_pad_new("source", GST_PAD_SRC);
    gst_pad_set_active(in.src, TRUE);
    CHECK(in.sink && gst_pad_link(in.src, in.sink) == GST_PAD_LINK_OK, "connect mux input");
    return in;
}

static void disconnect_input(GstElement *mux, Input *in)
{
    if (in->src && in->sink)
        gst_pad_unlink(in->src, in->sink);
    if (in->sink) {
        gst_element_release_request_pad(mux, in->sink);
        gst_object_unref(in->sink);
        in->sink = NULL;
    }
    if (in->src) {
        gst_pad_set_active(in->src, FALSE);
        gst_object_unref(in->src);
        in->src = NULL;
    }
}

static gboolean send_frame(Input *in, guint index)
{
    GstVideoInfo info;
    GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGBA",
                                        "width", G_TYPE_INT, WIDTH, "height", G_TYPE_INT,
                                        HEIGHT, "framerate", GST_TYPE_FRACTION, 30, 1, NULL);
    GstSegment segment;
    gchar *stream = g_strdup_printf("source-%u", index);
    gst_segment_init(&segment, GST_FORMAT_TIME);
    gboolean ok = gst_pad_push_event(in->src, gst_event_new_stream_start(stream));
    ok &= gst_pad_push_event(in->src, gst_event_new_caps(caps));
    ok &= gst_pad_push_event(in->src, gst_event_new_segment(&segment));
    gst_caps_unref(caps);
    g_free(stream);
    gst_video_info_set_format(&info, GST_VIDEO_FORMAT_RGBA, WIDTH, HEIGHT);
    GstBuffer *frame = gst_buffer_new_allocate(NULL, info.size, NULL);
    gst_buffer_memset(frame, 0, 0x40, info.size);
    GST_BUFFER_PTS(frame) = index * GST_SECOND / 30;
    return ok && gst_pad_push(in->src, frame) == GST_FLOW_OK;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    CHECK(gst_nvstreammux_register(NULL), "register portable mux");
    CHECK(gst_nvtracker_register(NULL), "register portable tracker");
    GstElement *mux = gst_element_factory_make("nvstreammux", NULL);
    GstElement *tracker = gst_element_factory_make("nvtracker", NULL);
    CHECK(mux && tracker, "create mux and tracker");
    if (!mux || !tracker)
        return 1;
    g_object_set(mux, "batch-size", 1, "batched-push-timeout", 1000, "width", WIDTH, "height",
                 HEIGHT, NULL);
    g_object_set(tracker, "ll-lib-file", NVMOT_MOCK_SO, "sub-batches", "1:1", "tracker-width",
                 WIDTH, "tracker-height", HEIGHT, NULL);
    Receiver r = {0};
    g_mutex_init(&r.lock);
    g_cond_init(&r.cond);
    GstPad *mux_src = gst_element_get_static_pad(mux, "src");
    GstPad *tracker_sink = gst_element_get_static_pad(tracker, "sink");
    GstPad *tracker_src = gst_element_get_static_pad(tracker, "src");
    GstPad *receiver = gst_pad_new("receiver", GST_PAD_SINK);
    gst_pad_set_element_private(receiver, &r);
    gst_pad_set_chain_function(receiver, receive_buffer);
    gst_pad_set_event_function(receiver, receive_event);
    gst_pad_set_active(receiver, TRUE);
    CHECK(gst_pad_link(mux_src, tracker_sink) == GST_PAD_LINK_OK, "mux to tracker");
    CHECK(gst_pad_link(tracker_src, receiver) == GST_PAD_LINK_OK, "tracker to receiver");
    gst_pad_add_probe(mux_src, GST_PAD_PROBE_TYPE_BUFFER, add_object, NULL, NULL);
    Input input[NSOURCES] = {0};
    input[0] = connect_input(mux, 0);
    input[1] = connect_input(mux, 1);
    CHECK(gst_element_set_state(tracker, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE,
          "start tracker");
    CHECK(gst_element_set_state(mux, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE, "start mux");
    CHECK(send_frame(&input[0], 0), "source 0 frame");
    CHECK(send_frame(&input[1], 1), "source 1 frame");
    CHECK(wait_count(&r, 0, 1, 0) && wait_count(&r, 1, 1, 0), "first frames arrive");
    guint64 id0 = r.ids[0], id1 = r.ids[1];
    CHECK(id0 != UNTRACKED_OBJECT_ID && id1 != UNTRACKED_OBJECT_ID && id0 != id1,
          "initial sources occupy distinct tracker contexts");

    CHECK(gst_pad_push_event(input[0].src, gst_event_new_eos()), "source 0 EOS");
    disconnect_input(mux, &input[0]); /* source removed immediately after natural EOS */
    CHECK(wait_count(&r, 0, 1, 1), "mux emits per-source EOS after released source frame");
    g_mutex_lock(&r.lock);
    CHECK(r.pad_deleted[0] == 0, "natural EOS does not delete the demux branch");
    g_mutex_unlock(&r.lock);
    input[2] = connect_input(mux, 2);
    CHECK(send_frame(&input[2], 2), "replacement source 2 frame");
    CHECK(wait_count(&r, 2, 1, 0), "replacement frame arrives");
    CHECK(r.ids[2] == id0, "new source reuses only retired context slot");
    CHECK(send_frame(&input[1], 1), "peer source frame");
    CHECK(wait_count(&r, 1, 2, 0) && r.ids[1] == id1, "peer tracker state preserved");

    disconnect_input(mux, &input[1]);
    CHECK(wait_count(&r, 1, 1, 2), "mux emits pad-deleted on release");
    input[3] = connect_input(mux, 3);
    CHECK(send_frame(&input[3], 3), "replacement source 3 frame");
    CHECK(wait_count(&r, 3, 1, 0) && r.ids[3] == id1,
          "pad deletion frees the second context slot");

    gst_element_set_state(mux, GST_STATE_NULL);
    gst_element_set_state(tracker, GST_STATE_NULL);
    for (guint i = 0; i < NSOURCES; i++)
        disconnect_input(mux, &input[i]);
    gst_pad_set_active(receiver, FALSE);
    gst_object_unref(receiver);
    gst_object_unref(mux_src);
    gst_object_unref(tracker_sink);
    gst_object_unref(tracker_src);
    gst_object_unref(mux);
    gst_object_unref(tracker);
    g_mutex_clear(&r.lock);
    g_cond_clear(&r.cond);
    if (failures)
        fprintf(stderr, "%d tracker mux contract checks failed\n", failures);
    return failures ? 1 : 0;
}
