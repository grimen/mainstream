/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsmodelmux — join inference meta from parallel model branches onto the
 * primary pad's (sink_0) buffer. For each source id, objects and frame-level
 * meta of the same frame (running-time PTS within half a frame) on the other
 * pads are copied in; older buffers there are dropped, newer ones wait for
 * their frame. Output EOS follows sink_0. CLOSED-SET name; clean-room.
 * Not nvdsmetamux (no config-file / pts-tolerance / active-pad).
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdsmodelmux.h"

#include <gst/base/gstaggregator.h>
#include <string.h>

#include "gstnvdsmeta.h"

GST_DEBUG_CATEGORY_STATIC(gst_nvdsmodelmux_debug);
#define GST_CAT_DEFAULT gst_nvdsmodelmux_debug

#define VIDEO_CAPS                                                                                 \
    "video/x-raw, format=(string){ RGBA, NV12, I420, RGB, BGR, BGRx }; "                           \
    "video/x-raw(memory:NVMM), format=(string){ RGBA, NV12, I420 }"

typedef struct _GstNvDsModelMux {
    GstAggregator parent;
} GstNvDsModelMux;

typedef struct _GstNvDsModelMuxClass {
    GstAggregatorClass parent_class;
} GstNvDsModelMuxClass;

#define GST_TYPE_NVDSMODELMUX (gst_nvdsmodelmux_get_type())
#define GST_NVDSMODELMUX(obj)                                                                      \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NVDSMODELMUX, GstNvDsModelMux))

G_DEFINE_TYPE(GstNvDsModelMux, gst_nvdsmodelmux, GST_TYPE_AGGREGATOR)

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink_%u", GST_PAD_SINK, GST_PAD_REQUEST, GST_STATIC_CAPS(VIDEO_CAPS));
static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(VIDEO_CAPS));

static GstAggregatorPad *find_primary_pad(GstNvDsModelMux *mux)
{
    GstAggregatorPad *found = NULL, *first = NULL;
    GList *l;

    GST_OBJECT_LOCK(mux);
    for (l = GST_ELEMENT_CAST(mux)->sinkpads; l; l = l->next) {
        GstAggregatorPad *p = GST_AGGREGATOR_PAD(l->data);
        if (!first)
            first = p;
        if (g_strcmp0(GST_PAD_NAME(p), "sink_0") == 0) {
            found = p;
            break;
        }
    }
    if (!found)
        found = first;
    GST_OBJECT_UNLOCK(mux);
    return found;
}

static NvDsFrameMeta *frame_by_source(NvDsBatchMeta *batch, guint source_id)
{
    NvDsMetaList *l;
    if (!batch)
        return NULL;
    for (l = batch->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *f = (NvDsFrameMeta *)l->data;
        if (f->source_id == source_id)
            return f;
    }
    return NULL;
}

/* Join the other branch's inference output for the same source into the
 * primary frame: objects (with their classifier / user meta) and frame-level
 * meta (frame user meta such as tensor or segmentation output, display meta). */
static void merge_frames(GstBuffer *dst_buf, GstBuffer *src_buf)
{
    NvDsBatchMeta *dst = gst_buffer_get_nvds_batch_meta(dst_buf);
    NvDsBatchMeta *src = gst_buffer_get_nvds_batch_meta(src_buf);
    NvDsMetaList *l;

    if (!dst || !src || dst == src)
        return;
    nvds_acquire_meta_lock(dst);
    for (l = src->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *sf = (NvDsFrameMeta *)l->data;
        NvDsFrameMeta *df = frame_by_source(dst, sf->source_id);
        if (!df)
            continue;
        if (sf->obj_meta_list)
            nvds_copy_obj_meta_list(sf->obj_meta_list, df);
        if (sf->frame_user_meta_list)
            nvds_copy_frame_user_meta_list(sf->frame_user_meta_list, df);
        if (sf->display_meta_list)
            nvds_copy_display_meta_list(sf->display_meta_list, df);
    }
    nvds_release_meta_lock(dst);
}

static GstClockTime buffer_running_time(GstAggregatorPad *p, GstBuffer *b)
{
    GstClockTime pts = GST_BUFFER_PTS(b);
    GstClockTime rt;

    if (!GST_CLOCK_TIME_IS_VALID(pts))
        return GST_CLOCK_TIME_NONE;
    GST_OBJECT_LOCK(p);
    rt = gst_segment_to_running_time(&p->segment, GST_FORMAT_TIME, pts);
    GST_OBJECT_UNLOCK(p);
    return rt;
}

/* Where another pad's head buffer sits relative to the primary frame. */
typedef enum { HEAD_NONE, HEAD_STALE, HEAD_SAME, HEAD_FUTURE } HeadPos;

typedef struct {
    GstAggregatorPad *primary;
    GstClockTime primary_rt;
    GstClockTime tolerance;
    GstBuffer *out;
} JoinCtx;

static HeadPos head_position(const JoinCtx *ctx, GstAggregatorPad *p, GstBuffer *head)
{
    GstClockTime rt;

    if (!head)
        return HEAD_NONE;
    rt = buffer_running_time(p, head);
    /* No usable timestamps on either side: pair buffers in arrival order. */
    if (!GST_CLOCK_TIME_IS_VALID(rt) || !GST_CLOCK_TIME_IS_VALID(ctx->primary_rt))
        return HEAD_SAME;
    if (rt + ctx->tolerance < ctx->primary_rt)
        return HEAD_STALE;
    if (rt > ctx->primary_rt + ctx->tolerance)
        return HEAD_FUTURE;
    return HEAD_SAME;
}

static GstFlowReturn foreach_sink_pad(GstNvDsModelMux *mux,
                                      GstFlowReturn (*fn)(GstNvDsModelMux *, GstAggregatorPad *,
                                                          gpointer),
                                      gpointer user)
{
    GstIterator *it = gst_element_iterate_sink_pads(GST_ELEMENT(mux));
    GValue v = G_VALUE_INIT;
    gboolean done = FALSE;
    GstFlowReturn ret = GST_FLOW_OK;

    while (!done) {
        switch (gst_iterator_next(it, &v)) {
            case GST_ITERATOR_OK: {
                GstAggregatorPad *p = GST_AGGREGATOR_PAD(g_value_get_object(&v));
                ret = fn(mux, p, user);
                g_value_reset(&v);
                if (ret != GST_FLOW_OK) {
                    done = TRUE;
                    break;
                }
                break;
            }
            case GST_ITERATOR_RESYNC:
                gst_iterator_resync(it);
                ret = GST_FLOW_OK;
                break;
            case GST_ITERATOR_ERROR:
            case GST_ITERATOR_DONE:
                done = TRUE;
                break;
        }
    }
    g_value_unset(&v);
    gst_iterator_free(it);
    return ret;
}

/* Drop buffers older than the primary frame; wait while a pad that is not
 * EOS has nothing queued that could still match it. */
static GstFlowReturn settle_other(GstNvDsModelMux *mux, GstAggregatorPad *p, gpointer user)
{
    JoinCtx *ctx = user;
    (void)mux;
    if (p == ctx->primary)
        return GST_FLOW_OK;
    for (;;) {
        GstBuffer *head = gst_aggregator_pad_peek_buffer(p);
        HeadPos pos = head_position(ctx, p, head);
        if (head)
            gst_buffer_unref(head);
        if (pos == HEAD_STALE) {
            gst_aggregator_pad_drop_buffer(p);
            continue;
        }
        if (pos == HEAD_NONE && !gst_aggregator_pad_is_eos(p))
            return GST_AGGREGATOR_FLOW_NEED_DATA;
        return GST_FLOW_OK;
    }
}

static GstFlowReturn join_other(GstNvDsModelMux *mux, GstAggregatorPad *p, gpointer user)
{
    JoinCtx *ctx = user;
    GstBuffer *head;
    (void)mux;
    if (p == ctx->primary)
        return GST_FLOW_OK;
    head = gst_aggregator_pad_peek_buffer(p);
    if (head_position(ctx, p, head) == HEAD_SAME) {
        merge_frames(ctx->out, head);
        gst_aggregator_pad_drop_buffer(p);
    }
    if (head)
        gst_buffer_unref(head);
    return GST_FLOW_OK;
}

static GstFlowReturn flush_other(GstNvDsModelMux *mux, GstAggregatorPad *p, gpointer user)
{
    (void)mux;
    if (p != user)
        while (gst_aggregator_pad_drop_buffer(p))
            ;
    return GST_FLOW_OK;
}

static GstFlowReturn gst_nvdsmodelmux_aggregate(GstAggregator *agg, gboolean timeout)
{
    GstNvDsModelMux *mux = GST_NVDSMODELMUX(agg);
    GstBuffer *head, *out;
    GstFlowReturn ret;
    JoinCtx ctx;

    (void)timeout;
    ctx.primary = find_primary_pad(mux);
    if (!ctx.primary)
        return GST_AGGREGATOR_FLOW_NEED_DATA;

    head = gst_aggregator_pad_peek_buffer(ctx.primary);
    if (!head) {
        /* Output follows the primary pad: nothing left to attach meta to. */
        if (gst_aggregator_pad_is_eos(ctx.primary)) {
            foreach_sink_pad(mux, flush_other, ctx.primary);
            return GST_FLOW_EOS;
        }
        return GST_AGGREGATOR_FLOW_NEED_DATA;
    }
    ctx.primary_rt = buffer_running_time(ctx.primary, head);
    /* Same frame = within half a frame period; exact PTS when unknown. */
    ctx.tolerance = GST_BUFFER_DURATION_IS_VALID(head) ? GST_BUFFER_DURATION(head) / 2 : 0;
    gst_buffer_unref(head);
    ctx.out = NULL;

    ret = foreach_sink_pad(mux, settle_other, &ctx);
    if (ret != GST_FLOW_OK)
        return ret;

    out = gst_aggregator_pad_pop_buffer(ctx.primary);
    if (!out)
        return GST_AGGREGATOR_FLOW_NEED_DATA;
    ctx.out = gst_buffer_make_writable(out);
    foreach_sink_pad(mux, join_other, &ctx);
    return gst_aggregator_finish_buffer(agg, ctx.out);
}

static GstClockTime gst_nvdsmodelmux_get_next_time(GstAggregator *agg)
{
    (void)agg;
    return GST_CLOCK_TIME_NONE;
}

static GstFlowReturn gst_nvdsmodelmux_update_src_caps(GstAggregator *agg, GstCaps *caps,
                                                      GstCaps **ret)
{
    GstNvDsModelMux *mux = GST_NVDSMODELMUX(agg);
    GstAggregatorPad *primary = find_primary_pad(mux);
    GstCaps *cur = NULL;

    if (primary)
        cur = gst_pad_get_current_caps(GST_PAD(primary));
    *ret = cur ? cur : gst_caps_ref(caps);
    return GST_FLOW_OK;
}

static void gst_nvdsmodelmux_class_init(GstNvDsModelMuxClass *klass)
{
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstAggregatorClass *agg_class = GST_AGGREGATOR_CLASS(klass);

    gst_element_class_set_static_metadata(element_class, "nvdsmodelmux", "Codec/Muxer",
                                          "Join NvDsObjectMeta from two inference sinks",
                                          "mainstream");
    gst_element_class_add_static_pad_template_with_gtype(element_class, &sink_template,
                                                         GST_TYPE_AGGREGATOR_PAD);
    gst_element_class_add_static_pad_template_with_gtype(element_class, &src_template,
                                                         GST_TYPE_AGGREGATOR_PAD);

    agg_class->aggregate = GST_DEBUG_FUNCPTR(gst_nvdsmodelmux_aggregate);
    agg_class->get_next_time = GST_DEBUG_FUNCPTR(gst_nvdsmodelmux_get_next_time);
    agg_class->update_src_caps = GST_DEBUG_FUNCPTR(gst_nvdsmodelmux_update_src_caps);
}

static void gst_nvdsmodelmux_init(GstNvDsModelMux *mux)
{
    (void)mux;
}

gboolean gst_nvdsmodelmux_register(GstPlugin *plugin)
{
    GST_DEBUG_CATEGORY_INIT(gst_nvdsmodelmux_debug, "nvdsmodelmux", 0, "nvdsmodelmux");
    return gst_element_register(plugin, "nvdsmodelmux", GST_RANK_PRIMARY, GST_TYPE_NVDSMODELMUX);
}
