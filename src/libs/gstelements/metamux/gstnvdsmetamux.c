/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * nvdsmetamux — CPU GstAggregator that merges NvDsBatchMeta from N sink
 * pads onto the active pad's buffer. Property names/defaults from GREEN
 * gstnvdsmetamux.cpp (active-pad, pts-tolerance, config-file).
 *
 * Matching (DS 9.1 README): for every frame of the active buffer, each other
 * pad is searched for the nearest-PTS frame of the same source_id; it is
 * merged only when within pts-tolerance. Branch buffers are held per pad
 * (at most MAX_HELD) until they can no longer be the nearest match, so a
 * branch that drops or adds a frame re-aligns instead of drifting.
 */
#ifdef HAVE_CONFIG_H
#include "config.h"
#endif

#include "gstnvdsmetamux.h"

#include <gst/base/gstaggregator.h>
#include <gst/video/video.h>
#include <string.h>

#include "gstnvdsinfer.h"
#include "gstnvdsmeta.h"

GST_DEBUG_CATEGORY_STATIC(gst_nvdsmetamux_debug);
#define GST_CAT_DEFAULT gst_nvdsmetamux_debug

#define DEFAULT_PTS_TOLERANCE 60000
/* DS keeps up to MAX_BUF_CNT (4) buffers per branch pad. */
#define MAX_HELD 4
#define AUDIO_FIELDS                                                                               \
    "format=(string){ S16LE, F32LE }, layout=(string)interleaved, channels=(int)1, "               \
    "rate=(int)[ 1, MAX ]"
#define MUX_CAPS                                                                                   \
    "video/x-raw, format=(string){ RGBA, NV12, I420, RGB, BGR, BGRx }; "                           \
    "video/x-raw(memory:NVMM), format=(string){ RGBA, NV12, I420 }; "                              \
    "audio/x-raw, " AUDIO_FIELDS "; "                                                              \
    "audio/x-raw(memory:NVMM), " AUDIO_FIELDS

enum { PROP_0, PROP_ACTIVE_PAD, PROP_PTS_TOLERANCE, PROP_CONFIG_FILE };

typedef struct _GstNvDsMetaMux {
    GstAggregator parent;
    gchar *active_sink_pad;
    gint64 pts_tolerance;
    gchar *config_file_path;
    gboolean enable;
    gboolean config_file_parse_successful;
    GHashTable *model_source_map;
    /* source_id -> last merged branch PTS / last active frame PTS (+1 so a
     * zero PTS is distinguishable from "absent"). Aggregator thread only. */
    GHashTable *last_matched;
    GHashTable *last_active;
} GstNvDsMetaMux;

typedef struct _GstNvDsMetaMuxClass {
    GstAggregatorClass parent_class;
} GstNvDsMetaMuxClass;

#define GST_TYPE_NVDSMETAMUX (gst_nvdsmetamux_get_type())
#define GST_NVDSMETAMUX(obj)                                                                       \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NVDSMETAMUX, GstNvDsMetaMux))

G_DEFINE_TYPE(GstNvDsMetaMux, gst_nvdsmetamux, GST_TYPE_AGGREGATOR)

/* Sink pad: holds branch buffers popped for PTS search. */
typedef struct _GstNvDsMetaMuxPad {
    GstAggregatorPad parent;
    GQueue held;
    /* Sources observed on this branch. A source that has appeared is waited
     * for; a source that never has (a pad the branch mux does not link) is
     * omitted so preroll can finish. Ids >= 64 disable omission. */
    guint64 seen_sources;
    gboolean seen_high;
} GstNvDsMetaMuxPad;

typedef struct _GstNvDsMetaMuxPadClass {
    GstAggregatorPadClass parent_class;
} GstNvDsMetaMuxPadClass;

#define GST_TYPE_NVDSMETAMUX_PAD (gst_nvdsmetamux_pad_get_type())
#define GST_NVDSMETAMUX_PAD(obj)                                                                   \
    (G_TYPE_CHECK_INSTANCE_CAST((obj), GST_TYPE_NVDSMETAMUX_PAD, GstNvDsMetaMuxPad))

G_DEFINE_TYPE(GstNvDsMetaMuxPad, gst_nvdsmetamux_pad, GST_TYPE_AGGREGATOR_PAD)

static void held_clear(GstNvDsMetaMuxPad *p)
{
    GstBuffer *b;
    while ((b = g_queue_pop_head(&p->held)) != NULL)
        gst_buffer_unref(b);
}

static void pad_reset_seen(GstNvDsMetaMuxPad *p)
{
    p->seen_sources = 0;
    p->seen_high = FALSE;
}

static GstFlowReturn gst_nvdsmetamux_pad_flush(GstAggregatorPad *pad, GstAggregator *agg)
{
    GstNvDsMetaMuxPad *p = GST_NVDSMETAMUX_PAD(pad);
    (void)agg;
    held_clear(p);
    pad_reset_seen(p);
    return GST_FLOW_OK;
}

static void gst_nvdsmetamux_pad_finalize(GObject *object)
{
    held_clear(GST_NVDSMETAMUX_PAD(object));
    G_OBJECT_CLASS(gst_nvdsmetamux_pad_parent_class)->finalize(object);
}

static void gst_nvdsmetamux_pad_class_init(GstNvDsMetaMuxPadClass *klass)
{
    G_OBJECT_CLASS(klass)->finalize = gst_nvdsmetamux_pad_finalize;
    GST_AGGREGATOR_PAD_CLASS(klass)->flush = GST_DEBUG_FUNCPTR(gst_nvdsmetamux_pad_flush);
}

static void gst_nvdsmetamux_pad_init(GstNvDsMetaMuxPad *pad)
{
    g_queue_init(&pad->held);
}

static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink_%u", GST_PAD_SINK, GST_PAD_REQUEST, GST_STATIC_CAPS(MUX_CAPS));
static GstStaticPadTemplate src_template =
    GST_STATIC_PAD_TEMPLATE("src", GST_PAD_SRC, GST_PAD_ALWAYS, GST_STATIC_CAPS(MUX_CAPS));

static void model_ids_free(gpointer data)
{
    g_array_unref((GArray *)data);
}

/* Returns a new reference, or NULL when there are no sink pads. */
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
    if (found)
        gst_object_ref(found);
    GST_OBJECT_UNLOCK(mux);
    return found;
}

/* PTS tables store pts + 1 so that PTS 0 is distinguishable from absent. */
static gboolean pts_lookup(GHashTable *t, guint source_id, GstClockTime *out)
{
    gpointer v;
    if (!g_hash_table_lookup_extended(t, GUINT_TO_POINTER(source_id), NULL, &v))
        return FALSE;
    *out = (GstClockTime)GPOINTER_TO_SIZE(v) - 1;
    return TRUE;
}

static void pts_store(GHashTable *t, guint source_id, GstClockTime pts)
{
    g_hash_table_insert(t, GUINT_TO_POINTER(source_id), GSIZE_TO_POINTER((gsize)(pts + 1)));
}

static void reset_tracking(GstNvDsMetaMux *mux)
{
    g_hash_table_remove_all(mux->last_matched);
    g_hash_table_remove_all(mux->last_active);
}

/* map: model unique id -> allowed source ids (DS model_source_map). */
static gboolean source_needed(GHashTable *map, gint unique_component_id, guint source_id)
{
    GArray *ids = g_hash_table_lookup(map, GINT_TO_POINTER(unique_component_id));
    guint i;

    if (!ids)
        return TRUE;
    if (ids->len >= 1 && g_array_index(ids, gint, 0) == -1)
        return TRUE;
    for (i = 0; i < ids->len; i++) {
        if (g_array_index(ids, gint, i) == (gint)source_id)
            return TRUE;
    }
    return FALSE;
}

/* DS gst_nvdsmetamux_filter_metadata: object meta and classifier meta by
 * unique_component_id, frame tensor output meta by NvDsInferTensorMeta
 * unique_id. */
static void filter_frame(GHashTable *map, NvDsFrameMeta *frame)
{
    GList *drop = NULL, *l;

    for (l = frame->obj_meta_list; l; l = l->next) {
        NvDsObjectMeta *o = (NvDsObjectMeta *)l->data;
        GList *drop_cls = NULL, *c;
        if (!source_needed(map, o->unique_component_id, frame->source_id)) {
            drop = g_list_prepend(drop, o);
            continue;
        }
        for (c = o->classifier_meta_list; c; c = c->next) {
            NvDsClassifierMeta *cm = (NvDsClassifierMeta *)c->data;
            if (!source_needed(map, cm->unique_component_id, frame->source_id))
                drop_cls = g_list_prepend(drop_cls, cm);
        }
        for (c = drop_cls; c; c = c->next)
            nvds_remove_classifier_meta_from_obj(o, (NvDsClassifierMeta *)c->data);
        g_list_free(drop_cls);
    }
    for (l = drop; l; l = l->next)
        nvds_remove_obj_meta_from_frame(frame, (NvDsObjectMeta *)l->data);
    g_list_free(drop);

    drop = NULL;
    for (l = frame->frame_user_meta_list; l; l = l->next) {
        NvDsUserMeta *um = (NvDsUserMeta *)l->data;
        NvDsInferTensorMeta *tm;
        if (um->base_meta.meta_type != NVDSINFER_TENSOR_OUTPUT_META || !um->user_meta_data)
            continue;
        tm = (NvDsInferTensorMeta *)um->user_meta_data;
        if (!source_needed(map, (gint)tm->unique_id, frame->source_id))
            drop = g_list_prepend(drop, um);
    }
    for (l = drop; l; l = l->next)
        nvds_remove_user_meta_from_frame(frame, (NvDsUserMeta *)l->data);
    g_list_free(drop);
}

static GstClockTimeDiff abs_diff(GstClockTime a, GstClockTime b)
{
    GstClockTimeDiff d = GST_CLOCK_DIFF(a, b);
    return d < 0 ? -d : d;
}

/* Nearest-PTS search over the held buffers of one branch pad (DS
 * gst_nvdsmetamux_search_nearest): walk them in arrival order and stop at the
 * first frame of source_id whose PTS is >= target. Returns the matched frame
 * (owned by a held buffer) or NULL when nothing is within tolerance. */
static NvDsFrameMeta *search_held(GstNvDsMetaMuxPad *p, guint source_id, GstClockTime target,
                                  gint64 tol_us)
{
    NvDsFrameMeta *nearest = NULL;
    GList *hl;

    for (hl = p->held.head; hl; hl = hl->next) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(hl->data);
        NvDsMetaList *l;
        for (l = bm ? bm->frame_meta_list : NULL; l; l = l->next) {
            NvDsFrameMeta *f = (NvDsFrameMeta *)l->data;
            if (f->source_id != source_id)
                continue;
            if (!GST_CLOCK_TIME_IS_VALID(target) || !GST_CLOCK_TIME_IS_VALID(f->buf_pts))
                return f; /* no timing to match on: oldest frame of the source */
            if (!nearest || abs_diff(f->buf_pts, target) < abs_diff(nearest->buf_pts, target))
                nearest = f;
            if (f->buf_pts >= target)
                goto found;
        }
    }
found:
    if (nearest && abs_diff(nearest->buf_pts, target) / 1000 > (GstClockTimeDiff)tol_us)
        nearest = NULL;
    return nearest;
}

static GstClockTime frame_target(NvDsFrameMeta *f, GstBuffer *buf)
{
    return GST_CLOCK_TIME_IS_VALID(f->buf_pts) ? f->buf_pts : GST_BUFFER_PTS(buf);
}

/* TRUE when this held batch has already reached `target` and lists other
 * sources but not `source_id`. Parallel-infer branches publish one batch of
 * only the sources linked to that branch; waiting for the missing source
 * never completes and the active pad stalls in preroll. A batch that is
 * entirely earlier than `target` does not count: a later buffer may still
 * carry the source (a dropped frame realigns that way). */
static gboolean batch_omits_source_at(NvDsBatchMeta *bm, guint source_id, GstClockTime target)
{
    NvDsMetaList *l;
    gboolean any = FALSE;
    gboolean at_or_after = !GST_CLOCK_TIME_IS_VALID(target);

    if (!bm)
        return FALSE;
    for (l = bm->frame_meta_list; l; l = l->next) {
        NvDsFrameMeta *f = (NvDsFrameMeta *)l->data;
        any = TRUE;
        if (f->source_id == source_id)
            return FALSE;
        if (!GST_CLOCK_TIME_IS_VALID(f->buf_pts) || !GST_CLOCK_TIME_IS_VALID(target) ||
            f->buf_pts >= target)
            at_or_after = TRUE;
    }
    return any && at_or_after;
}

static void note_held_sources(GstNvDsMetaMuxPad *p, GstBuffer *buf)
{
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(buf);
    NvDsMetaList *l;
    for (l = bm ? bm->frame_meta_list : NULL; l; l = l->next) {
        guint id = ((NvDsFrameMeta *)l->data)->source_id;
        if (id >= 64) {
            p->seen_high = TRUE;
            continue;
        }
        p->seen_sources |= G_GUINT64_CONSTANT(1) << id;
    }
}

static void hold_buffer(GstNvDsMetaMuxPad *p, GstBuffer *buf)
{
    note_held_sources(p, buf);
    g_queue_push_tail(&p->held, buf);
}

/* A source observed on any held buffer of this pad is never treated as
 * omitted. Ids that do not fit the mask are never omitted either. */
static gboolean source_was_seen(GstNvDsMetaMuxPad *p, guint source_id)
{
    if (p->seen_high || source_id >= 64)
        return TRUE;
    return (p->seen_sources & (G_GUINT64_CONSTANT(1) << source_id)) != 0;
}

static gboolean frame_matches_target(NvDsFrameMeta *f, guint source_id, GstClockTime target)
{
    if (f->source_id != source_id)
        return FALSE;
    if (!GST_CLOCK_TIME_IS_VALID(target) || !GST_CLOCK_TIME_IS_VALID(f->buf_pts))
        return TRUE;
    return f->buf_pts >= target;
}

/* mainstream change (#462): every active frame must be satisfied by the
 * buffers already held. A real frame of that source wins over omission, and
 * omission applies only to a source this branch has never carried. */
static gboolean branch_reached(GstNvDsMetaMuxPad *p, GstBuffer *active_buf)
{
    NvDsBatchMeta *abm = gst_buffer_get_nvds_batch_meta(active_buf);
    NvDsMetaList *lf;

    for (lf = abm ? abm->frame_meta_list : NULL; lf; lf = lf->next) {
        NvDsFrameMeta *af = (NvDsFrameMeta *)lf->data;
        GstClockTime target = frame_target(af, active_buf);
        gboolean matched = FALSE;
        gboolean omitted = FALSE;
        GList *hl;
        for (hl = p->held.head; hl; hl = hl->next) {
            NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(hl->data);
            NvDsMetaList *l;
            for (l = bm ? bm->frame_meta_list : NULL; l; l = l->next) {
                if (frame_matches_target((NvDsFrameMeta *)l->data, af->source_id, target)) {
                    matched = TRUE;
                    break;
                }
            }
            if (matched)
                break;
        }
        if (matched)
            continue;
        if (!source_was_seen(p, af->source_id)) {
            for (hl = p->held.head; hl && !omitted; hl = hl->next) {
                NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(hl->data);
                omitted = batch_omits_source_at(bm, af->source_id, target);
            }
        }
        if (!omitted)
            return FALSE;
    }
    return TRUE;
}

/* Move branch buffers from the pad into the held queue until the branch
 * reaches the active buffer, holds MAX_HELD buffers, or is at EOS. Returns
 * FALSE when more branch data must arrive first (DS pulls these lazily; the
 * aggregator hands out one buffer per pad at a time, so wait instead). */
static gboolean fill_branch(GstNvDsMetaMuxPad *p, GstBuffer *active_buf, gboolean timeout)
{
    GstAggregatorPad *ap = GST_AGGREGATOR_PAD(p);
    while (g_queue_get_length(&p->held) < MAX_HELD && !branch_reached(p, active_buf)) {
        GstBuffer *b = gst_aggregator_pad_pop_buffer(ap);
        if (!b)
            return timeout || gst_aggregator_pad_is_eos(ap);
        hold_buffer(p, b);
    }
    return TRUE;
}

/* A held branch frame is stale once it can no longer be the nearest match
 * for any later active frame of its source: it is older than the last
 * branch frame merged for that source (DS check_past_frame), or a later held
 * frame of the same source is not newer than the last active frame. */
static gboolean frame_stale(GstNvDsMetaMux *mux, GstNvDsMetaMuxPad *p, guint buf_idx,
                            NvDsFrameMeta *f)
{
    GstClockTime last;
    guint i, n = g_queue_get_length(&p->held);

    if (!GST_CLOCK_TIME_IS_VALID(f->buf_pts))
        return TRUE;
    if (pts_lookup(mux->last_matched, f->source_id, &last) && f->buf_pts < last)
        return TRUE;
    if (!pts_lookup(mux->last_active, f->source_id, &last))
        return FALSE;
    for (i = buf_idx; i < n; i++) {
        NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(g_queue_peek_nth(&p->held, i));
        NvDsMetaList *l;
        for (l = bm ? bm->frame_meta_list : NULL; l; l = l->next) {
            NvDsFrameMeta *g = (NvDsFrameMeta *)l->data;
            if (g != f && g->source_id == f->source_id && GST_CLOCK_TIME_IS_VALID(g->buf_pts) &&
                g->buf_pts > f->buf_pts && g->buf_pts <= last)
                return TRUE;
        }
    }
    return FALSE;
}

static gboolean buffer_stale(GstNvDsMetaMux *mux, GstNvDsMetaMuxPad *p, guint buf_idx)
{
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(g_queue_peek_nth(&p->held, buf_idx));
    NvDsMetaList *l;
    if (!bm)
        return TRUE;
    for (l = bm->frame_meta_list; l; l = l->next) {
        if (!frame_stale(mux, p, buf_idx, (NvDsFrameMeta *)l->data))
            return FALSE;
    }
    return TRUE;
}

/* DS gst_nvdsmetamux_return_buffer: release stale branch buffers from the
 * head, and never hold more than MAX_HELD - 1 after an output. */
static void trim_held(GstNvDsMetaMux *mux, GstNvDsMetaMuxPad *p)
{
    while (!g_queue_is_empty(&p->held) &&
           (g_queue_get_length(&p->held) >= MAX_HELD || buffer_stale(mux, p, 0)))
        gst_buffer_unref(g_queue_pop_head(&p->held));
}

static gpointer ref_pad(gconstpointer pad, gpointer user)
{
    (void)user;
    return gst_object_ref((gpointer)pad);
}

/* Reffed copy of the sink pad list. */
static GList *snapshot_sink_pads(GstNvDsMetaMux *mux)
{
    GList *pads;
    GST_OBJECT_LOCK(mux);
    pads = g_list_copy_deep(GST_ELEMENT_CAST(mux)->sinkpads, ref_pad, NULL);
    GST_OBJECT_UNLOCK(mux);
    return pads;
}

static void merge_branches(GstNvDsMetaMux *mux, GstBuffer *out, GstAggregatorPad *active,
                           GList *pads)
{
    NvDsBatchMeta *dst = gst_buffer_get_nvds_batch_meta(out);
    NvDsMetaList *lf;
    gint64 tol;

    if (!dst)
        return;
    GST_OBJECT_LOCK(mux);
    tol = mux->pts_tolerance;
    GST_OBJECT_UNLOCK(mux);

    nvds_acquire_meta_lock(dst);
    for (lf = dst->frame_meta_list; lf; lf = lf->next) {
        NvDsFrameMeta *df = (NvDsFrameMeta *)lf->data;
        GstClockTime target = frame_target(df, out);
        GList *l;
        for (l = pads; l; l = l->next) {
            GstNvDsMetaMuxPad *p = GST_NVDSMETAMUX_PAD(l->data);
            NvDsFrameMeta *sf;
            if ((GstAggregatorPad *)p == active)
                continue;
            sf = search_held(p, df->source_id, target, tol);
            if (!sf)
                continue;
            nvds_copy_obj_meta_list(sf->obj_meta_list, df);
            nvds_copy_display_meta_list(sf->display_meta_list, df);
            nvds_copy_frame_user_meta_list(sf->frame_user_meta_list, df);
            if (GST_CLOCK_TIME_IS_VALID(sf->buf_pts))
                pts_store(mux->last_matched, df->source_id, sf->buf_pts);
        }
        if (GST_CLOCK_TIME_IS_VALID(target))
            pts_store(mux->last_active, df->source_id, target);
    }
    nvds_release_meta_lock(dst);
}

static void filter_output(GstNvDsMetaMux *mux, GstBuffer *out)
{
    NvDsBatchMeta *bm = gst_buffer_get_nvds_batch_meta(out);
    GHashTable *map = NULL;
    NvDsMetaList *lf;

    if (!bm)
        return;
    GST_OBJECT_LOCK(mux); /* config-file may be re-parsed while PLAYING */
    if (mux->config_file_parse_successful)
        map = g_hash_table_ref(mux->model_source_map);
    GST_OBJECT_UNLOCK(mux);
    if (!map)
        return;
    nvds_acquire_meta_lock(bm);
    for (lf = bm->frame_meta_list; lf; lf = lf->next)
        filter_frame(map, (NvDsFrameMeta *)lf->data);
    nvds_release_meta_lock(bm);
    g_hash_table_unref(map);
}

/* Drop whatever branch data is queued (active pad ended, or merging off). */
static void discard_branch_data(GstNvDsMetaMuxPad *p)
{
    GstBuffer *b;
    held_clear(p);
    while ((b = gst_aggregator_pad_pop_buffer(GST_AGGREGATOR_PAD(p))) != NULL)
        gst_buffer_unref(b);
}

/* DS nvdsmetamux_parse_config_file: [property] enable / active-pad /
 * pts-tolerance, [group-N] src-ids-model-<unique-id>=id;id;... Any load or
 * value error posts GST_LIBRARY_ERROR_SETTINGS and leaves the element's
 * settings untouched. Unknown groups and keys are ignored. */
static gboolean parse_config(GstNvDsMetaMux *mux, const gchar *path)
{
    GKeyFile *kf;
    GError *err = NULL;
    gchar **groups = NULL, **g;
    gchar *detail = NULL;
    gboolean have_enable = FALSE, enable = TRUE, have_tol = FALSE;
    gchar *active = NULL;
    gint64 tol = 0;
    GHashTable *map;

    GST_OBJECT_LOCK(mux);
    mux->config_file_parse_successful = FALSE;
    GST_OBJECT_UNLOCK(mux);
    if (!path || path[0] == '\0')
        return FALSE;

    map = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, model_ids_free);
    kf = g_key_file_new();
    g_key_file_set_list_separator(kf, ';');
    if (!g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, &err)) {
        detail = g_strdup(err ? err->message : "load failed");
        goto fail;
    }
    if (!g_key_file_has_group(kf, "property")) {
        detail = g_strdup("Group 'property' not specified");
        goto fail;
    }

    groups = g_key_file_get_groups(kf, NULL);
    for (g = groups; g && *g; g++) {
        gchar **keys, **k;
        gboolean is_prop = g_strcmp0(*g, "property") == 0;
        if (!is_prop && !g_str_has_prefix(*g, "group-"))
            continue;
        keys = g_key_file_get_keys(kf, *g, NULL, NULL);
        for (k = keys; k && *k && !err; k++) {
            if (is_prop && g_strcmp0(*k, "enable") == 0) {
                enable = g_key_file_get_boolean(kf, *g, *k, &err);
                have_enable = TRUE;
            }
            else if (is_prop && g_strcmp0(*k, "active-pad") == 0) {
                g_free(active);
                active = g_key_file_get_string(kf, *g, *k, &err);
            }
            else if (is_prop && g_strcmp0(*k, "pts-tolerance") == 0) {
                tol = g_key_file_get_int64(kf, *g, *k, &err);
                have_tol = TRUE;
            }
            else if (!is_prop && g_str_has_prefix(*k, "src-ids-model-")) {
                const gchar *rest = *k + strlen("src-ids-model-");
                gchar *end = NULL;
                gint64 model_id = g_ascii_strtoll(rest, &end, 10);
                gsize n = 0, i;
                gint *list;
                GArray *arr;
                if (end == rest)
                    continue;
                list = g_key_file_get_integer_list(kf, *g, *k, &n, &err);
                if (!list)
                    break;
                arr = g_array_sized_new(FALSE, FALSE, sizeof(gint), (guint)n);
                for (i = 0; i < n; i++)
                    g_array_append_val(arr, list[i]);
                g_free(list);
                g_hash_table_insert(map, GINT_TO_POINTER((gint)model_id), arr);
            }
        }
        if (err)
            detail =
                g_strdup_printf("Error while setting property, in group %s %s", *g, err->message);
        g_strfreev(keys);
        if (detail)
            goto fail;
    }

    GST_OBJECT_LOCK(mux);
    if (have_enable)
        mux->enable = enable;
    if (active) {
        g_free(mux->active_sink_pad);
        mux->active_sink_pad = active;
        active = NULL;
    }
    if (have_tol)
        mux->pts_tolerance = tol;
    g_hash_table_unref(mux->model_source_map);
    mux->model_source_map = map;
    mux->config_file_parse_successful = TRUE;
    GST_OBJECT_UNLOCK(mux);
    g_strfreev(groups);
    g_key_file_free(kf);
    GST_DEBUG_OBJECT(mux, "parsed config-file %s", path);
    return TRUE;

fail:
    GST_ELEMENT_ERROR(mux, LIBRARY, SETTINGS, ("Failed to parse config file:%s", path),
                      ("%s", detail));
    g_free(detail);
    g_free(active);
    g_clear_error(&err);
    g_strfreev(groups);
    g_key_file_free(kf);
    g_hash_table_unref(map);
    return FALSE;
}

static gboolean keep_branch_event(GstEvent *event)
{
    switch (GST_EVENT_TYPE(event)) {
        case GST_EVENT_EOS:
        case GST_EVENT_SEGMENT:
        case GST_EVENT_CAPS:
        case GST_EVENT_STREAM_START:
        case GST_EVENT_GAP:
        case GST_EVENT_FLUSH_STOP:
        case GST_EVENT_SEGMENT_DONE:
        case GST_EVENT_STREAM_GROUP_DONE:
            return TRUE;
        default:
            return !GST_EVENT_IS_SERIALIZED(event);
    }
}

/* DS gst_nvdsmetamux_sink_event: only the active pad's serialized events go
 * downstream (plus the aggregator bookkeeping events every pad needs), so N
 * branches do not produce N copies of custom events or tags. */
static gboolean gst_nvdsmetamux_sink_event(GstAggregator *agg, GstAggregatorPad *pad,
                                           GstEvent *event)
{
    GstNvDsMetaMux *mux = GST_NVDSMETAMUX(agg);

    if (!keep_branch_event(event)) {
        GstAggregatorPad *active = find_active_pad(mux);
        gboolean branch = active && active != pad;
        if (active)
            gst_object_unref(active);
        if (branch) {
            GST_DEBUG_OBJECT(pad, "dropping branch event %" GST_PTR_FORMAT, event);
            gst_event_unref(event);
            return TRUE;
        }
    }
    return GST_AGGREGATOR_CLASS(gst_nvdsmetamux_parent_class)->sink_event(agg, pad, event);
}

static GstFlowReturn gst_nvdsmetamux_aggregate(GstAggregator *agg, gboolean timeout)
{
    GstNvDsMetaMux *mux = GST_NVDSMETAMUX(agg);
    GstAggregatorPad *active;
    GstBuffer *out;
    GList *pads, *l;
    gboolean enable;
    GstFlowReturn ret;

    active = find_active_pad(mux);
    if (!active)
        return GST_AGGREGATOR_FLOW_NEED_DATA;
    pads = snapshot_sink_pads(mux);

    if (!gst_aggregator_pad_has_buffer(active)) {
        gboolean all_eos = TRUE;
        gboolean active_eos = gst_aggregator_pad_is_eos(active);
        for (l = pads; l; l = l->next) {
            GstAggregatorPad *p = l->data;
            if (active_eos && p != active)
                discard_branch_data(GST_NVDSMETAMUX_PAD(p));
            if (!gst_aggregator_pad_is_eos(p))
                all_eos = FALSE;
        }
        ret = all_eos ? GST_FLOW_EOS : GST_AGGREGATOR_FLOW_NEED_DATA;
        goto done;
    }

    GST_OBJECT_LOCK(mux);
    enable = mux->enable;
    GST_OBJECT_UNLOCK(mux);

    if (enable) {
        GstBuffer *peek = gst_aggregator_pad_peek_buffer(active);
        gboolean ready = peek != NULL;
        for (l = pads; l && ready; l = l->next) {
            if (l->data != active)
                ready = fill_branch(GST_NVDSMETAMUX_PAD(l->data), peek, timeout);
        }
        if (peek)
            gst_buffer_unref(peek);
        if (!ready) {
            ret = GST_AGGREGATOR_FLOW_NEED_DATA;
            goto done;
        }
    }

    out = gst_aggregator_pad_pop_buffer(active);
    if (!out) { /* flushed meanwhile */
        ret = GST_AGGREGATOR_FLOW_NEED_DATA;
        goto done;
    }
    out = gst_buffer_make_writable(out);

    if (enable) {
        merge_branches(mux, out, active, pads);
        filter_output(mux, out);
    }
    for (l = pads; l; l = l->next) {
        GstNvDsMetaMuxPad *p = GST_NVDSMETAMUX_PAD(l->data);
        if ((GstAggregatorPad *)p == active)
            continue;
        if (enable) {
            /* Keep every branch moving even when this output needed nothing
             * from it (no batch meta, other sources): take one more pending
             * buffer, then release whatever is stale. */
            trim_held(mux, p);
            if (g_queue_get_length(&p->held) < MAX_HELD) {
                GstBuffer *b = gst_aggregator_pad_pop_buffer(GST_AGGREGATOR_PAD(p));
                if (b) {
                    hold_buffer(p, b);
                    trim_held(mux, p);
                }
            }
        }
        else {
            GstBuffer *b = gst_aggregator_pad_pop_buffer(GST_AGGREGATOR_PAD(p));
            held_clear(p);
            if (b)
                gst_buffer_unref(b);
        }
    }
    ret = gst_aggregator_finish_buffer(agg, out);

done:
    g_list_free_full(pads, gst_object_unref);
    gst_object_unref(active);
    return ret;
}

static gboolean gst_nvdsmetamux_start(GstAggregator *agg)
{
    reset_tracking(GST_NVDSMETAMUX(agg));
    return TRUE;
}

static gboolean gst_nvdsmetamux_stop(GstAggregator *agg)
{
    GstNvDsMetaMux *mux = GST_NVDSMETAMUX(agg);
    GList *pads = snapshot_sink_pads(mux), *l;
    for (l = pads; l; l = l->next) {
        GstNvDsMetaMuxPad *p = GST_NVDSMETAMUX_PAD(l->data);
        held_clear(p);
        pad_reset_seen(p);
    }
    g_list_free_full(pads, gst_object_unref);
    reset_tracking(mux);
    return TRUE;
}

static GstFlowReturn gst_nvdsmetamux_flush(GstAggregator *agg)
{
    reset_tracking(GST_NVDSMETAMUX(agg));
    return GST_FLOW_OK;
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

    if (active) {
        cur = gst_pad_get_current_caps(GST_PAD(active));
        gst_object_unref(active);
    }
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
        g_hash_table_unref(mux->model_source_map);
    g_hash_table_destroy(mux->last_matched);
    g_hash_table_destroy(mux->last_active);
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
                                                         GST_TYPE_NVDSMETAMUX_PAD);
    gst_element_class_add_static_pad_template_with_gtype(element_class, &src_template,
                                                         GST_TYPE_AGGREGATOR_PAD);

    agg_class->aggregate = GST_DEBUG_FUNCPTR(gst_nvdsmetamux_aggregate);
    agg_class->sink_event = GST_DEBUG_FUNCPTR(gst_nvdsmetamux_sink_event);
    agg_class->start = GST_DEBUG_FUNCPTR(gst_nvdsmetamux_start);
    agg_class->stop = GST_DEBUG_FUNCPTR(gst_nvdsmetamux_stop);
    agg_class->flush = GST_DEBUG_FUNCPTR(gst_nvdsmetamux_flush);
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
    mux->last_matched = g_hash_table_new(g_direct_hash, g_direct_equal);
    mux->last_active = g_hash_table_new(g_direct_hash, g_direct_equal);
}

gboolean gst_nvdsmetamux_register(GstPlugin *plugin)
{
    GST_DEBUG_CATEGORY_INIT(gst_nvdsmetamux_debug, "nvdsmetamux", 0, "nvdsmetamux");
    return gst_element_register(plugin, "nvdsmetamux", GST_RANK_PRIMARY, GST_TYPE_NVDSMETAMUX);
}
