/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsmetamux — CPU GstAggregator that merges NvDsBatchMeta from N sink
 * pads onto the active pad's buffer. Property names/defaults from GREEN
 * gstnvdsmetamux.cpp (active-pad, pts-tolerance, config-file).
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdsmetamux.h"

#include <gst/base/gstaggregator.h>
#include <gst/video/video.h>
#include <string.h>

#include "gstnvdsmeta.h"

GST_DEBUG_CATEGORY_STATIC(gst_nvdsmetamux_debug);
#define GST_CAT_DEFAULT gst_nvdsmetamux_debug

#define DEFAULT_PTS_TOLERANCE 60000
#define VIDEO_CAPS                                                                                 \
    "video/x-raw, format=(string){ RGBA, NV12, I420, RGB, BGR, BGRx }; "                           \
    "video/x-raw(memory:NVMM), format=(string){ RGBA, NV12, I420 }"

enum { PROP_0, PROP_ACTIVE_PAD, PROP_PTS_TOLERANCE, PROP_CONFIG_FILE };

typedef struct _GstNvDsMetaMux {
    GstAggregator parent;
    gchar *active_sink_pad;
    gint64 pts_tolerance;
    gchar *config_file_path;
    gboolean enable;
    gboolean config_file_parse_successful;
    GHashTable *model_source_map;
} GstNvDsMetaMux;

typedef struct _GstNvDsMetaMuxClass {
    GstAggregatorClass parent_class;
} GstNvDsMetaMuxClass;

#define GST_TYPE_NVDSMETAMUX (gst_nvdsmetamux_get_type())
#define GST_NVDSMETAMUX(obj)                                                                       \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NVDSMETAMUX, GstNvDsMetaMux))

G_DEFINE_TYPE(GstNvDsMetaMux, gst_nvdsmetamux, GST_TYPE_AGGREGATOR)

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink_%u", GST_PAD_SINK, GST_PAD_REQUEST, GST_STATIC_CAPS(VIDEO_CAPS));
static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(VIDEO_CAPS));

static void model_ids_free(gpointer data)
{
    g_array_unref((GArray *)data);
}

static GstAggregatorPad *find_active_pad(GstNvDsMetaMux *mux)
{
    GstAggregatorPad *found = NULL, *first = NULL;
    GList *l;

    GST_OBJECT_LOCK(mux);
    for (l = GST_ELEMENT_CAST(mux)->sinkpads; l; l = l->next) {
        GstAggregatorPad *p = GST_AGGREGATOR_PAD(l->data);
        if (!first)
            first = p;
        if (mux->active_sink_pad && g_strcmp0(GST_PAD_NAME(p), mux->active_sink_pad) == 0) {
            found = p;
            break;
        }
    }
    if (!found)
        found = first;
    GST_OBJECT_UNLOCK(mux);
    return found;
}

static gboolean pts_within_tol(GstClockTime a, GstClockTime b, gint64 tol_us)
{
    GstClockTimeDiff d;
    if (!GST_CLOCK_TIME_IS_VALID(a) || !GST_CLOCK_TIME_IS_VALID(b))
        return TRUE;
    d = GST_CLOCK_DIFF(a, b);
    if (d < 0)
        d = -d;
    return (d / 1000) <= (GstClockTimeDiff)tol_us;
}

static gboolean source_needed(GstNvDsMetaMux *mux, gint unique_component_id, guint source_id)
{
    GArray *ids;
    guint i;

    if (!mux->config_file_parse_successful)
        return TRUE;
    ids = g_hash_table_lookup(mux->model_source_map, GINT_TO_POINTER(unique_component_id));
    if (!ids)
        return TRUE;
    if (ids->len == 1 && g_array_index(ids, gint, 0) == -1)
        return TRUE;
    for (i = 0; i < ids->len; i++) {
        if (g_array_index(ids, gint, i) == (gint)source_id)
            return TRUE;
    }
    return FALSE;
}

static void filter_frame(GstNvDsMetaMux *mux, NvDsFrameMeta *frame)
{
    GList *drop = NULL, *l;

    for (l = frame->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *o = (NvDsObjectMeta *)l->data;
        if (!source_needed(mux, o->unique_component_id, frame->source_id))
            drop = g_list_prepend(drop, o);
    }
    for (l = drop; l; l = l->next)
        nvds_remove_obj_meta_from_frame(frame, (NvDsObjectMeta *)l->data);
    g_list_free(drop);
}

static NvDsFrameMeta *match_frame(NvDsBatchMeta *batch, guint source_id, GstClockTime pts,
                                  gint64 tol_us)
{
    NvDsMetaList *l;
    NvDsFrameMeta *best = NULL;
    GstClockTimeDiff best_d = G_MAXINT64;

    if (!batch)
        return NULL;
    for (l = batch->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *f = (NvDsFrameMeta *)l->data;
        GstClockTime fp = GST_CLOCK_TIME_IS_VALID(f->buf_pts) ? f->buf_pts : pts;
        GstClockTimeDiff d;
        if (f->source_id != source_id)
            continue;
        if (!pts_within_tol(fp, pts, tol_us))
            continue;
        if (!GST_CLOCK_TIME_IS_VALID(fp) || !GST_CLOCK_TIME_IS_VALID(pts))
            return f;
        d = GST_CLOCK_DIFF(fp, pts);
        if (d < 0)
            d = -d;
        if (!best || d < best_d) {
            best = f;
            best_d = d;
        }
    }
    return best;
}

static void merge_from_buf(GstNvDsMetaMux *mux, GstBuffer *dst_buf, GstBuffer *src_buf)
{
    NvDsBatchMeta *dst = gst_buffer_get_nvds_batch_meta(dst_buf);
    NvDsBatchMeta *src = gst_buffer_get_nvds_batch_meta(src_buf);
    NvDsMetaList *l;

    if (!dst || !src)
        return;
    nvds_acquire_meta_lock(dst);
    for (l = dst->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *df = (NvDsFrameMeta *)l->data;
        GstClockTime pts =
            GST_CLOCK_TIME_IS_VALID(df->buf_pts) ? df->buf_pts : GST_BUFFER_PTS(dst_buf);
        NvDsFrameMeta *sf = match_frame(src, df->source_id, pts, mux->pts_tolerance);
        if (!sf)
            continue;
        nvds_copy_obj_meta_list(sf->obj_meta_list, df);
        nvds_copy_display_meta_list(sf->display_meta_list, df);
        nvds_copy_frame_user_meta_list(sf->frame_user_meta_list, df);
    }
    nvds_release_meta_lock(dst);
}

static gboolean parse_config(GstNvDsMetaMux *mux, const gchar *path)
{
    GKeyFile *kf;
    GError *err = NULL;
    gchar **groups, **g;
    mux->config_file_parse_successful = FALSE;
    g_hash_table_remove_all(mux->model_source_map);
    if (!path || path[0] == '\0')
        return FALSE;

    kf = g_key_file_new();
    g_key_file_set_list_separator(kf, ';');
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &err)) {
        GST_WARNING_OBJECT(mux, "config-file %s: %s", path, err ? err->message : "load failed");
        g_clear_error(&err);
        g_key_file_free(kf);
        return FALSE;
    }
    if (!g_key_file_has_group(kf, "property")) {
        GST_WARNING_OBJECT(mux, "config-file %s: missing [property]", path);
        g_key_file_free(kf);
        return FALSE;
    }

    groups = g_key_file_get_groups(kf, NULL);
    for (g = groups; g && *g; g++) {
        if (g_strcmp0(*g, "property") == 0) {
            gchar **keys, **k;
            keys = g_key_file_get_keys(kf, *g, NULL, NULL);
            for (k = keys; k && *k; k++) {
                if (g_strcmp0(*k, "enable") == 0) {
                    mux->enable = g_key_file_get_boolean(kf, *g, *k, NULL);
                }
                else if (g_strcmp0(*k, "active-pad") == 0) {
                    gchar *v = g_key_file_get_string(kf, *g, *k, NULL);
                    g_free(mux->active_sink_pad);
                    mux->active_sink_pad = v;
                }
                else if (g_strcmp0(*k, "pts-tolerance") == 0) {
                    mux->pts_tolerance = g_key_file_get_integer(kf, *g, *k, NULL);
                }
                /* unknown keys: accept no-op */
            }
            g_strfreev(keys);
        }
        else if (g_str_has_prefix(*g, "group-")) {
            gchar **keys, **k;
            keys = g_key_file_get_keys(kf, *g, NULL, NULL);
            for (k = keys; k && *k; k++) {
                const gchar *rest;
                gint64 model_id;
                gchar *end = NULL;
                gsize n = 0;
                gint *list;
                GArray *arr;
                guint i;
                if (!g_str_has_prefix(*k, "src-ids-model-"))
                    continue;
                rest = *k + strlen("src-ids-model-");
                model_id = g_ascii_strtoll(rest, &end, 10);
                if (end == rest)
                    continue;
                list = g_key_file_get_integer_list(kf, *g, *k, &n, NULL);
                if (!list)
                    continue;
                arr = g_array_new(FALSE, FALSE, sizeof(gint));
                for (i = 0; i < n; i++)
                    g_array_append_val(arr, list[i]);
                g_free(list);
                g_hash_table_insert(mux->model_source_map, GINT_TO_POINTER((gint)model_id), arr);
            }
            g_strfreev(keys);
        }
    }
    g_strfreev(groups);
    g_key_file_free(kf);
    mux->config_file_parse_successful = TRUE;
    GST_DEBUG_OBJECT(mux, "parsed config-file %s", path);
    return TRUE;
}

static GstFlowReturn
foreach_sink_pad(GstNvDsMetaMux *mux,
                 GstFlowReturn (*fn)(GstNvDsMetaMux *, GstAggregatorPad *, gpointer), gpointer user)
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

static GstFlowReturn check_ready(GstNvDsMetaMux *mux, GstAggregatorPad *p, gpointer user)
{
    gboolean *any_live = user;
    (void)mux;
    if (!gst_aggregator_pad_is_eos(p))
        *any_live = TRUE;
    if (!gst_aggregator_pad_is_eos(p) && !gst_aggregator_pad_has_buffer(p))
        return GST_AGGREGATOR_FLOW_NEED_DATA;
    return GST_FLOW_OK;
}

static GstFlowReturn drop_other(GstNvDsMetaMux *mux, GstAggregatorPad *p, gpointer user)
{
    GstAggregatorPad *active = user;
    GstBuffer *drop;
    (void)mux;
    if (p == active)
        return GST_FLOW_OK;
    drop = gst_aggregator_pad_pop_buffer(p);
    if (drop)
        gst_buffer_unref(drop);
    return GST_FLOW_OK;
}

typedef struct {
    GstAggregatorPad *active;
    GstBuffer *out;
} MergeCtx;

static GstFlowReturn merge_other(GstNvDsMetaMux *mux, GstAggregatorPad *p, gpointer user)
{
    MergeCtx *ctx = user;
    GstBuffer *other;
    if (p == ctx->active)
        return GST_FLOW_OK;
    other = gst_aggregator_pad_peek_buffer(p);
    if (!other)
        return GST_FLOW_OK;
    merge_from_buf(mux, ctx->out, other);
    gst_buffer_unref(other);
    return GST_FLOW_OK;
}

static GstFlowReturn gst_nvdsmetamux_aggregate(GstAggregator *agg, gboolean timeout)
{
    GstNvDsMetaMux *mux = GST_NVDSMETAMUX(agg);
    GstAggregatorPad *active;
    GstBuffer *out = NULL;
    gboolean any_live = FALSE;
    GstFlowReturn ready;

    (void)timeout;
    active = find_active_pad(mux);
    if (!active)
        return GST_AGGREGATOR_FLOW_NEED_DATA;

    ready = foreach_sink_pad(mux, check_ready, &any_live);
    if (ready != GST_FLOW_OK)
        return ready;

    if (!gst_aggregator_pad_has_buffer(active)) {
        if (!any_live)
            return GST_FLOW_EOS;
        return GST_AGGREGATOR_FLOW_NEED_DATA;
    }

    out = gst_aggregator_pad_pop_buffer(active);
    if (!out)
        return GST_AGGREGATOR_FLOW_NEED_DATA;
    out = gst_buffer_make_writable(out);

    if (mux->enable) {
        MergeCtx ctx = {active, out};
        NvDsBatchMeta *bm;
        NvDsMetaList *lf;
        foreach_sink_pad(mux, merge_other, &ctx);
        bm = gst_buffer_get_nvds_batch_meta(out);
        if (bm) {
            nvds_acquire_meta_lock(bm);
            for (lf = bm->frame_meta_list; lf; lf = lf->next)
                filter_frame(mux, (NvDsFrameMeta *)lf->data);
            nvds_release_meta_lock(bm);
        }
    }

    foreach_sink_pad(mux, drop_other, active);
    return gst_aggregator_finish_buffer(agg, out);
}

static GstClockTime gst_nvdsmetamux_get_next_time(GstAggregator *agg)
{
    (void)agg;
    return GST_CLOCK_TIME_NONE;
}

static GstFlowReturn gst_nvdsmetamux_update_src_caps(GstAggregator *agg, GstCaps *caps,
                                                     GstCaps **ret)
{
    GstNvDsMetaMux *mux = GST_NVDSMETAMUX(agg);
    GstAggregatorPad *active = find_active_pad(mux);
    GstCaps *cur = NULL;

    if (active)
        cur = gst_pad_get_current_caps(GST_PAD(active));
    *ret = cur ? cur : gst_caps_ref(caps);
    return GST_FLOW_OK;
}

static void gst_nvdsmetamux_set_property(GObject *object, guint prop_id, const GValue *value,
                                         GParamSpec *pspec)
{
    GstNvDsMetaMux *mux = GST_NVDSMETAMUX(object);

    switch (prop_id) {
        case PROP_ACTIVE_PAD:
            GST_OBJECT_LOCK(mux);
            g_free(mux->active_sink_pad);
            mux->active_sink_pad = g_value_dup_string(value);
            GST_OBJECT_UNLOCK(mux);
            break;
        case PROP_PTS_TOLERANCE:
            GST_OBJECT_LOCK(mux);
            mux->pts_tolerance = g_value_get_int64(value);
            GST_OBJECT_UNLOCK(mux);
            break;
        case PROP_CONFIG_FILE: {
            gchar *path;
            GST_OBJECT_LOCK(mux);
            g_free(mux->config_file_path);
            mux->config_file_path = g_value_dup_string(value);
            path = g_strdup(mux->config_file_path);
            GST_OBJECT_UNLOCK(mux);
            parse_config(mux, path);
            g_free(path);
            break;
        }
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_nvdsmetamux_get_property(GObject *object, guint prop_id, GValue *value,
                                         GParamSpec *pspec)
{
    GstNvDsMetaMux *mux = GST_NVDSMETAMUX(object);

    switch (prop_id) {
        case PROP_ACTIVE_PAD:
            GST_OBJECT_LOCK(mux);
            g_value_set_string(value, mux->active_sink_pad);
            GST_OBJECT_UNLOCK(mux);
            break;
        case PROP_PTS_TOLERANCE:
            GST_OBJECT_LOCK(mux);
            g_value_set_int64(value, mux->pts_tolerance);
            GST_OBJECT_UNLOCK(mux);
            break;
        case PROP_CONFIG_FILE:
            GST_OBJECT_LOCK(mux);
            g_value_set_string(value, mux->config_file_path);
            GST_OBJECT_UNLOCK(mux);
            break;
        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void gst_nvdsmetamux_finalize(GObject *object)
{
    GstNvDsMetaMux *mux = GST_NVDSMETAMUX(object);
    g_free(mux->active_sink_pad);
    g_free(mux->config_file_path);
    if (mux->model_source_map)
        g_hash_table_destroy(mux->model_source_map);
    G_OBJECT_CLASS(gst_nvdsmetamux_parent_class)->finalize(object);
}

static void gst_nvdsmetamux_class_init(GstNvDsMetaMuxClass *klass)
{
    GObjectClass *gobject_class = G_OBJECT_CLASS(klass);
    GstElementClass *element_class = GST_ELEMENT_CLASS(klass);
    GstAggregatorClass *agg_class = GST_AGGREGATOR_CLASS(klass);

    gobject_class->set_property = gst_nvdsmetamux_set_property;
    gobject_class->get_property = gst_nvdsmetamux_get_property;
    gobject_class->finalize = gst_nvdsmetamux_finalize;

    g_object_class_install_property(
        gobject_class, PROP_ACTIVE_PAD,
        g_param_spec_string("active-pad", "Active Sink Pad",
                            "Active sink pad which buffer will transfer to src pad", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_PTS_TOLERANCE,
        g_param_spec_int64("pts-tolerance", "Time Diff Tolerance",
                           "Time diff tolerance when search the same frame of the same source id "
                           "in microseconds",
                           G_MININT64, G_MAXINT64, DEFAULT_PTS_TOLERANCE,
                           (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));
    g_object_class_install_property(
        gobject_class, PROP_CONFIG_FILE,
        g_param_spec_string("config-file", "Preprocess Config File", "Preprocess Config File", NULL,
                            (GParamFlags)(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS)));

    gst_element_class_set_static_metadata(element_class, "nvdsmetamux", "Codec/Muxer",
                                          "Mux NvDsBatchMeta from N pads onto the active pad",
                                          "mainstream");
    gst_element_class_add_static_pad_template_with_gtype(element_class, &sink_template,
                                                         GST_TYPE_AGGREGATOR_PAD);
    gst_element_class_add_static_pad_template_with_gtype(element_class, &src_template,
                                                         GST_TYPE_AGGREGATOR_PAD);

    agg_class->aggregate = GST_DEBUG_FUNCPTR(gst_nvdsmetamux_aggregate);
    agg_class->get_next_time = GST_DEBUG_FUNCPTR(gst_nvdsmetamux_get_next_time);
    agg_class->update_src_caps = GST_DEBUG_FUNCPTR(gst_nvdsmetamux_update_src_caps);
}

static void gst_nvdsmetamux_init(GstNvDsMetaMux *mux)
{
    mux->active_sink_pad = NULL;
    mux->pts_tolerance = DEFAULT_PTS_TOLERANCE;
    mux->config_file_path = NULL;
    mux->enable = TRUE;
    mux->config_file_parse_successful = FALSE;
    mux->model_source_map =
        g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, model_ids_free);
}

gboolean gst_nvdsmetamux_register(GstPlugin *plugin)
{
    GST_DEBUG_CATEGORY_INIT(gst_nvdsmetamux_debug, "nvdsmetamux", 0, "nvdsmetamux");
    return gst_element_register(plugin, "nvdsmetamux", GST_RANK_PRIMARY, GST_TYPE_NVDSMETAMUX);
}
