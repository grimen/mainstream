/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Latency measurement API: includes/nvds_latency_meta.h and
 * includes/nvds_latency_meta_internal.h. Clean-room from the open headers and
 * Apache call sites only; see HIDDEN-API.md "Latency meta family" for the
 * call-site evidence behind each choice below.
 *
 *  - Timestamps are wall-clock milliseconds as gdouble: the header gives
 *    NvDsFrameLatencyInfo.latency in ms, and it is a difference of these
 *    timestamps.
 *  - Env switches are process configuration, sampled once when the latency
 *    API is first used, matching exported-switch usage in Apache call sites.
 *  - A component entry is one NvDsUserMeta (NVDS_LATENCY_MEASUREMENT_META)
 *    on batch_user_meta_list holding a heap NvDsMetaCompLatency. copy/release
 *    get the NvDsUserMeta * (A1 user-meta convention; demux copy_user_meta).
 *  - nvds_measure_buffer_latency reports one entry per frame in the batch
 *    that has latency metas matching (source_id, frame_num). The reference
 *    input time is the earliest in_system_timestamp among them, which is the
 *    decoder stamp when one exists (the decoder is the first component).
 */
#include "gstnvdsmeta.h"
#include "nvds_audio_meta.h"
#include "nvds_latency_meta.h"
#include "nvds_latency_meta_internal.h"
#include "nvdsmeta.h"

#include <gst/gst.h>
#include <string.h>

#define ENV_ENABLE "NVDS_ENABLE_LATENCY_MEASUREMENT"
#define ENV_SILENT "NVDS_LATENCY_MEASUREMENT_SILENT"
#define ENV_COMPONENT "NVDS_ENABLE_COMPONENT_LATENCY_MEASUREMENT"

/* Reference caps media type for nvds_add_reference_timestamp_meta. The
 * consumer (nvstreammux) matches on the meta API and reads the structure
 * fields, not the name. */
#define REF_CAPS_NAME "timestamp/x-nvds-latency"

static gsize latency_flags_ready;
/* FALSE is a cached result too. A negative sentinel keeps each public getter
 * to one atomic load after all switches are captured by the same initializer. */
static gint latency_switches[3] = {-1, -1, -1};
#if defined(__GNUC__)
__attribute__((noinline, cold))
#endif
static guint latency_flags_initialize(void)
{
    if (g_once_init_enter(&latency_flags_ready)) {
        guint enabled = g_getenv(ENV_ENABLE) != NULL;
        guint silent = g_getenv(ENV_SILENT) != NULL;
        guint component = g_getenv(ENV_COMPONENT) != NULL;
        g_atomic_int_set(&latency_switches[0], (gint)enabled);
        g_atomic_int_set(&latency_switches[1], (gint)component);
        g_atomic_int_set(&latency_switches[2], (gint)silent);
        g_once_init_leave(&latency_flags_ready, 1 + (enabled | (silent << 1) | (component << 2)));
    }
    return (guint)(gsize)g_atomic_pointer_get(&latency_flags_ready) - 1;
}
static inline guint latency_flags(void)
{
    gsize value = (gsize)g_atomic_pointer_get(&latency_flags_ready);
    return G_LIKELY(value) ? (guint)value - 1 : latency_flags_initialize();
}
#if defined(__GNUC__)
__attribute__((noinline, cold))
#endif
static gboolean latency_switch_initialize(unsigned index)
{
    latency_flags_initialize();
    return g_atomic_int_get(&latency_switches[index]);
}
static inline gboolean latency_switch(unsigned index)
{
    gint value = g_atomic_int_get(&latency_switches[index]);
    return G_LIKELY(value >= 0) ? value : latency_switch_initialize(index);
}
#if defined(__GNUC__)
__attribute__((aligned(32)))
#endif
gboolean nvds_get_enable_latency_measurement(void)
{
    return latency_switch(0);
}
#if defined(__GNUC__)
__attribute__((aligned(32)))
#endif
gboolean nvds_get_latency_measurement_silent(void)
{
    return latency_switch(2);
}
#if defined(__GNUC__)
__attribute__((aligned(32)))
#endif
gboolean nvds_get_enable_per_component_latency_measurement(void)
{
    return latency_switch(1);
}

static gboolean latency_active(void)
{
    return latency_flags() != 0;
}

static inline gdouble system_timestamp(void)
{
    return (gdouble)g_get_real_time() / 1000.0;
}

gdouble nvds_get_current_system_timestamp(void)
{
    return system_timestamp();
}

void *nvds_set_latency_metadata_ptr(void)
{
    return g_new0(NvDsMetaCompLatency, 1);
}

gpointer nvds_copy_latency_meta(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    if (!um || !um->user_meta_data)
        return NULL;
    /* Keep bulk copying in GLib/libc's CPU-dispatched implementation. */
    return g_memdup2(um->user_meta_data, sizeof(NvDsMetaCompLatency));
}

void nvds_release_latency_meta(gpointer data, gpointer user_data)
{
    (void)user_data;
    NvDsUserMeta *um = (NvDsUserMeta *)data;
    if (!um)
        return;
    gpointer payload = um->user_meta_data;
    um->user_meta_data = NULL;
    g_free(payload);
}

static NvDsMetaCompLatency *latency_of(NvDsUserMeta *um)
{
    if (!um || um->base_meta.meta_type != NVDS_LATENCY_MEASUREMENT_META)
        return NULL;
    return (NvDsMetaCompLatency *)um->user_meta_data;
}

NvDsUserMeta *nvds_set_input_system_timestamp(GstBuffer *buffer, gchar *element_name)
{
    if (!buffer || !latency_active())
        return NULL;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buffer);
    if (!batch)
        return NULL;

    NvDsMetaCompLatency *l = (NvDsMetaCompLatency *)nvds_set_latency_metadata_ptr();
    g_strlcpy(l->component_name, element_name ? element_name : "", MAX_COMPONENT_LEN);
    l->in_system_timestamp = nvds_get_current_system_timestamp();

    nvds_acquire_meta_lock(batch);
    NvDsUserMeta *um = nvds_acquire_user_meta_from_pool(batch);
    if (!um) {
        nvds_release_meta_lock(batch);
        g_free(l);
        return NULL;
    }
    um->user_meta_data = l;
    um->base_meta.meta_type = NVDS_LATENCY_MEASUREMENT_META;
    um->base_meta.copy_func = (NvDsMetaCopyFunc)nvds_copy_latency_meta;
    um->base_meta.release_func = (NvDsMetaReleaseFunc)nvds_release_latency_meta;
    nvds_add_user_meta_to_batch(batch, um);
    nvds_release_meta_lock(batch);
    return um;
}

gboolean nvds_set_output_system_timestamp(GstBuffer *buffer, gchar *element_name)
{
    if (!buffer || !element_name)
        return FALSE;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buffer);
    if (!batch)
        return FALSE;

    /* Match the input stamp of this component (name as stored, i.e.
     * truncated): prefer the latest entry with no output time yet, else
     * re-stamp the latest entry. */
    NvDsMetaCompLatency *open = NULL, *any = NULL;
    /* Use the same recursive mutex as the public lock API directly, avoiding
     * an exported wrapper call on each side of this small critical section. */
    g_rec_mutex_lock(&batch->meta_mutex);
    NvDsUserMetaList *first = batch->batch_user_meta_list;
    if (first && !first->next) {
        /* One entry has no ordering or open/closed choice to resolve. Avoid
         * fetching its old timestamp before writing the new timestamp. */
        NvDsMetaCompLatency *only = latency_of((NvDsUserMeta *)first->data);
        gboolean matched =
            only && strncmp(only->component_name, element_name, MAX_COMPONENT_LEN - 1) == 0;
        if (matched)
            only->out_system_timestamp = system_timestamp();
        g_rec_mutex_unlock(&batch->meta_mutex);
        return matched;
    }
    for (NvDsUserMetaList *n = batch->batch_user_meta_list; n; n = n->next) {
        NvDsMetaCompLatency *l = latency_of((NvDsUserMeta *)n->data);
        if (!l || strncmp(l->component_name, element_name, MAX_COMPONENT_LEN - 1) != 0)
            continue;
        if (!any || l->in_system_timestamp >= any->in_system_timestamp)
            any = l;
        if (l->out_system_timestamp == 0.0 &&
            (!open || l->in_system_timestamp >= open->in_system_timestamp))
            open = l;
    }
    NvDsMetaCompLatency *hit = open ? open : any;
    if (hit)
        hit->out_system_timestamp = system_timestamp();
    g_rec_mutex_unlock(&batch->meta_mutex);
    return hit != NULL;
}

/* frame_meta_list is a public field: an application may put anything in it.
 * Only video and audio frame metas identify a frame; anything else is
 * skipped. */
static gboolean frame_identity(gpointer frame, guint *source_id, guint *frame_num)
{
    NvDsBaseMeta *base = (NvDsBaseMeta *)frame;
    if (!base)
        return FALSE;
    if (base->meta_type == NVDS_FRAME_META) {
        NvDsFrameMeta *f = (NvDsFrameMeta *)frame;
        *source_id = f->source_id;
        *frame_num = (guint)f->frame_num;
        return TRUE;
    }
    if (base->meta_type == NVDS_AUDIO_FRAME_META) {
        NvDsAudioFrameMeta *f = (NvDsAudioFrameMeta *)frame;
        *source_id = f->source_id;
        *frame_num = (guint)f->frame_num;
        return TRUE;
    }
    return FALSE;
}

static void print_component_latency(NvDsBatchMeta *batch)
{
    for (NvDsUserMetaList *n = batch->batch_user_meta_list; n; n = n->next) {
        NvDsMetaCompLatency *l = latency_of((NvDsUserMeta *)n->data);
        if (!l)
            continue;
        g_print("Comp name = %s source_id = %u pad_index = %u frame_num = %u "
                "in_system_timestamp = %lf out_system_timestamp = %lf "
                "component_latency = %lf\n",
                l->component_name, l->source_id, l->pad_index, l->frame_num, l->in_system_timestamp,
                l->out_system_timestamp, l->out_system_timestamp - l->in_system_timestamp);
    }
}

guint nvds_measure_buffer_latency(GstBuffer *buf, NvDsFrameLatencyInfo *latency_info)
{
    if (!buf || !latency_info)
        return 0;
    NvDsBatchMeta *batch = gst_buffer_get_nvds_batch_meta(buf);
    if (!batch)
        return 0;

    gdouble now = nvds_get_current_system_timestamp();
    guint cap = batch->max_frames_in_batch ? batch->max_frames_in_batch : G_MAXUINT;
    guint count = 0;

    nvds_acquire_meta_lock(batch);
    if (nvds_get_enable_per_component_latency_measurement() &&
        !nvds_get_latency_measurement_silent())
        print_component_latency(batch);

    for (NvDsFrameMetaList *f = batch->frame_meta_list; f && count < cap; f = f->next) {
        guint source_id = 0, frame_num = 0;
        if (!frame_identity(f->data, &source_id, &frame_num))
            continue;
        gboolean found = FALSE;
        gdouble first_in = 0.0;
        for (NvDsUserMetaList *n = batch->batch_user_meta_list; n; n = n->next) {
            NvDsMetaCompLatency *l = latency_of((NvDsUserMeta *)n->data);
            if (!l || l->source_id != source_id || l->frame_num != frame_num ||
                l->in_system_timestamp <= 0.0)
                continue;
            if (!found || l->in_system_timestamp < first_in)
                first_in = l->in_system_timestamp;
            found = TRUE;
        }
        if (!found)
            continue;
        NvDsFrameLatencyInfo *out = &latency_info[count++];
        out->source_id = source_id;
        out->frame_num = frame_num;
        out->comp_in_timestamp = first_in;
        out->latency = now - first_in;
    }
    nvds_release_meta_lock(batch);
    return count;
}

static void ref_meta_set(GstCaps **caps, gdouble out_ts, guint frame_id)
{
    GstCaps *c = gst_caps_make_writable(*caps);
    gst_caps_set_simple(c, "frame_num", G_TYPE_INT, (gint)frame_id, "out_timestamp", G_TYPE_DOUBLE,
                        out_ts, NULL);
    *caps = c;
}

/* These field names are fixed for every decoder stamp. Intern them once,
 * rather than hashing all four strings for every buffer. */
static const GQuark *ref_field_ids(void)
{
    static gsize ready;
    static GQuark ids[4];
    if (g_once_init_enter(&ready)) {
        ids[0] = g_quark_from_static_string("component_name");
        ids[1] = g_quark_from_static_string("frame_num");
        ids[2] = g_quark_from_static_string("in_timestamp");
        ids[3] = g_quark_from_static_string("out_timestamp");
        g_once_init_leave(&ready, 1);
    }
    return ids;
}

void nvds_add_reference_timestamp_meta(GstBuffer *buffer, gchar *element_name, guint frame_id)
{
    /* Same gate as nvds_set_input_system_timestamp: decoders may call this
     * for every buffer, so do nothing unless measurement is on. */
    if (!buffer || !latency_active() || !gst_buffer_is_writable(buffer))
        return;
    const gchar *name = element_name ? element_name : "";
    gdouble now = nvds_get_current_system_timestamp();

    /* A decoder may stamp its input buffer and then its output buffer; the
     * GstVideoDecoder base class copies untagged metas input -> output. If
     * this buffer already carries our stamp for the same component, keep its
     * in_timestamp and close it with the output time. */
    gpointer state = NULL;
    GstMeta *gm;
    while ((gm = gst_buffer_iterate_meta_filtered(buffer, &state,
                                                  GST_REFERENCE_TIMESTAMP_META_API_TYPE))) {
        GstReferenceTimestampMeta *rm = (GstReferenceTimestampMeta *)gm;
        if (!rm->reference || gst_caps_get_size(rm->reference) < 1)
            continue;
        const GstStructure *s = gst_caps_get_structure(rm->reference, 0);
        const gchar *cn = gst_structure_get_string(s, "component_name");
        if (!gst_structure_has_name(s, REF_CAPS_NAME) || g_strcmp0(cn, name) != 0)
            continue;
        ref_meta_set(&rm->reference, now, frame_id);
        return;
    }

    const GQuark *ids = ref_field_ids();
    GstCaps *caps = gst_caps_new_empty_simple(REF_CAPS_NAME);
    gst_structure_id_set(gst_caps_get_structure(caps, 0), ids[0], G_TYPE_STRING, name, ids[1],
                         G_TYPE_INT, (gint)frame_id, ids[2], G_TYPE_DOUBLE, now, ids[3],
                         G_TYPE_DOUBLE, now, NULL);
    gst_buffer_add_reference_timestamp_meta(buffer, caps, (GstClockTime)(now * GST_MSECOND),
                                            GST_CLOCK_TIME_NONE);
    gst_caps_unref(caps);
}
