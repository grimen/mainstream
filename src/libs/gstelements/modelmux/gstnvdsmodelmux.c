/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsmodelmux — join NvDsObjectMeta from two inference sinks onto the
 * primary pad's buffer. CLOSED-SET name; clean-room. Not nvdsmetamux
 * (no config-file / pts-tolerance / active-pad).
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

static void merge_objects(GstBuffer *dst_buf, GstBuffer *src_buf)
{
    NvDsBatchMeta *dst = gst_buffer_get_nvds_batch_meta(dst_buf);
    NvDsBatchMeta *src = gst_buffer_get_nvds_batch_meta(src_buf);
    NvDsMetaList *l;

    if (!dst || !src)
        return;
    nvds_acquire_meta_lock(dst);
    for (l = src->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *sf = (NvDsFrameMeta *)l->data;
        NvDsFrameMeta *df = frame_by_source(dst, sf->source_id);
        if (df && sf->obj_meta_list)
            nvds_copy_obj_meta_list(sf->obj_meta_list, df);
    }
    nvds_release_meta_lock(dst);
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

static GstFlowReturn check_ready(GstNvDsModelMux *mux, GstAggregatorPad *p, gpointer user)
{
    gboolean *any_live = user;
    (void)mux;
    if (!gst_aggregator_pad_is_eos(p))
        *any_live = TRUE;
    if (!gst_aggregator_pad_is_eos(p) && !gst_aggregator_pad_has_buffer(p))
        return GST_AGGREGATOR_FLOW_NEED_DATA;
    return GST_FLOW_OK;
}

static GstFlowReturn drop_other(GstNvDsModelMux *mux, GstAggregatorPad *p, gpointer user)
{
    GstAggregatorPad *primary = user;
    GstBuffer *drop;
    (void)mux;
    if (p == primary)
        return GST_FLOW_OK;
    drop = gst_aggregator_pad_pop_buffer(p);
    if (drop)
        gst_buffer_unref(drop);
    return GST_FLOW_OK;
}

typedef struct {
    GstAggregatorPad *primary;
    GstBuffer *out;
} MergeCtx;

static GstFlowReturn merge_other(GstNvDsModelMux *mux, GstAggregatorPad *p, gpointer user)
{
    MergeCtx *ctx = user;
    GstBuffer *other;
    (void)mux;
    if (p == ctx->primary)
        return GST_FLOW_OK;
    other = gst_aggregator_pad_peek_buffer(p);
    if (!other)
        return GST_FLOW_OK;
    merge_objects(ctx->out, other);
    gst_buffer_unref(other);
    return GST_FLOW_OK;
}

static GstFlowReturn gst_nvdsmodelmux_aggregate(GstAggregator *agg, gboolean timeout)
{
    GstNvDsModelMux *mux = GST_NVDSMODELMUX(agg);
    GstAggregatorPad *primary;
    GstBuffer *out;
    gboolean any_live = FALSE;
    GstFlowReturn ready;
    MergeCtx ctx;

    (void)timeout;
    primary = find_primary_pad(mux);
    if (!primary)
        return GST_AGGREGATOR_FLOW_NEED_DATA;

    ready = foreach_sink_pad(mux, check_ready, &any_live);
    if (ready != GST_FLOW_OK)
        return ready;

    if (!gst_aggregator_pad_has_buffer(primary)) {
        if (!any_live)
            return GST_FLOW_EOS;
        return GST_AGGREGATOR_FLOW_NEED_DATA;
    }

    out = gst_aggregator_pad_pop_buffer(primary);
    if (!out)
        return GST_AGGREGATOR_FLOW_NEED_DATA;
    out = gst_buffer_make_writable(out);

    ctx.primary = primary;
    ctx.out = out;
    foreach_sink_pad(mux, merge_other, &ctx);
    foreach_sink_pad(mux, drop_other, primary);
    return gst_aggregator_finish_buffer(agg, out);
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
