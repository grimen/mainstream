/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* The open gst-nvevent.h contract: source IDs on serialized downstream events. */
#include "gst-nvevent.h"

/* GStreamer 1.26 deprecates the GQuark structure calls and resolves each quark
 * through the process-wide table; from there the name is passed directly.
 * Older releases look the field up by an interned quark. */
#if GST_CHECK_VERSION(1, 26, 0)
static inline const GValue *source_id_value(GstEvent *event)
{
    return gst_structure_get_value(gst_event_get_structure(event), "source-id");
}
#else
static gint source_id_key;
#if defined(__GNUC__)
__attribute__((noinline, cold))
#endif
static void source_id_initialize(void)
{
    static gsize ready;
    if (g_once_init_enter(&ready)) {
        g_atomic_int_set(&source_id_key, (gint)g_quark_from_string("source-id"));
        g_once_init_leave(&ready, 1);
    }
}
static inline const GValue *source_id_value(GstEvent *event)
{
    GQuark key = (GQuark)g_atomic_int_get(&source_id_key);
    if (G_UNLIKELY(!key)) {
        source_id_initialize();
        key = (GQuark)g_atomic_int_get(&source_id_key);
    }
    return gst_structure_id_get_value(gst_event_get_structure(event), key);
}
#endif
static inline void parse_source_id(GstEvent *event, guint *source_id)
{
    if (!source_id)
        return;
    const GValue *value = source_id_value(event);
    if (value && G_VALUE_HOLDS_UINT(value))
        *source_id = g_value_get_uint(value);
}

/* gst-nvevent.h makes every per-source event STICKY | STICKY_MULTI "to ensure that
 * events are not dropped in case of leaky queue". A pad keeps one STICKY_MULTI event
 * per structure name, so the name carries the source id: one source's event never
 * replaces another's, and a repeat for the same source replaces its own (as
 * update-caps already does per stream). */
static GstStructure *source_structure(const char *name, guint source_id)
{
    gchar full[48];
    g_snprintf(full, sizeof full, "%s-%u", name, source_id);
    return gst_structure_new(full, "source-id", G_TYPE_UINT, source_id, NULL);
}

static GstEvent *source_event(GstEventType type, const char *name, guint source_id)
{
    return gst_event_new_custom(type, source_structure(name, source_id));
}

GstEvent *gst_nvevent_new_pad_added(guint source_id)
{
    return source_event((GstEventType)GST_NVEVENT_PAD_ADDED, "nv-pad-added", source_id);
}

GstEvent *gst_nvevent_new_pad_deleted(guint source_id)
{
    return source_event((GstEventType)GST_NVEVENT_PAD_DELETED, "nv-pad-deleted", source_id);
}

/* mainstream change: the parallel-infer sample emits stream-reset
 * when a source restarts. */
GstEvent *gst_nvevent_new_stream_reset(guint source_id)
{
    return source_event((GstEventType)GST_NVEVENT_STREAM_RESET, "nv-stream-reset", source_id);
}

void gst_nvevent_parse_pad_added(GstEvent *event, guint *source_id)
{
    parse_source_id(event, source_id);
}

void gst_nvevent_parse_pad_deleted(GstEvent *event, guint *source_id)
{
    parse_source_id(event, source_id);
}

void gst_nvevent_parse_stream_reset(GstEvent *event, guint *source_id)
{
    parse_source_id(event, source_id);
}

/* gst-nvevent.h stream-eos / stream-start. Savant dlopens these from
 * libnvdsgst_helper.so and reads "source-id" off the event structure.
 * The structure name matches Savant's own nv-stream-eos event. */
GstEvent *gst_nvevent_new_stream_eos(guint source_id)
{
    return source_event((GstEventType)GST_NVEVENT_STREAM_EOS, "nv-stream-eos", source_id);
}

void gst_nvevent_parse_stream_eos(GstEvent *event, guint *source_id)
{
    parse_source_id(event, source_id);
}

GstEvent *gst_nvevent_new_stream_start(guint source_id, gchar *stream_id)
{
    GstStructure *s = source_structure("nv-stream-start", source_id);
    gst_structure_set(s, "stream-id", G_TYPE_STRING, stream_id, NULL);
    return gst_event_new_custom((GstEventType)GST_NVEVENT_STREAM_START, s);
}

void gst_nvevent_parse_stream_start(GstEvent *event, guint *source_id, gchar **stream_id)
{
    const GstStructure *s = gst_event_get_structure(event);
    if (source_id)
        (void)gst_structure_get_uint(s, "source-id", source_id);
    if (stream_id) {
        const gchar *id = gst_structure_get_string(s, "stream-id");
        *stream_id = id ? g_strdup(id) : NULL;
    }
}

GstEvent *gst_nvevent_new_stream_segment(guint source_id, GstSegment *segment)
{
    if (!segment)
        return NULL;
    GstStructure *s = source_structure("nv-stream-segment", source_id);
    gst_structure_set(s, "segment", GST_TYPE_SEGMENT, segment, NULL);
    return gst_event_new_custom((GstEventType)GST_NVEVENT_STREAM_SEGMENT, s);
}
void gst_nvevent_parse_stream_segment(GstEvent *event, guint *source_id, GstSegment **segment)
{
    if (!event || GST_EVENT_TYPE(event) != (GstEventType)GST_NVEVENT_STREAM_SEGMENT)
        return;
    const GstStructure *s = gst_event_get_structure(event);
    if (source_id)
        gst_structure_get_uint(s, "source-id", source_id);
    if (segment) {
        /* Borrowed from the event: the caller hands it straight to
         * gst_event_new_segment(), which copies it, and never frees it. */
        const GValue *value = gst_structure_get_value(s, "segment");
        if (value && G_VALUE_HOLDS(value, GST_TYPE_SEGMENT))
            *segment = (GstSegment *)g_value_get_boxed(value);
    }
}

GstEvent *gst_nvevent_new_update_caps(guint pad_id, guint width, guint height, GstStructure *caps,
                                      gchar *stream_id, gboolean is_audio)
{
    /* Sticky-multi events need a distinct structure name per stream/media
     * identity. Caps and the stream string remain owned by the caller. */
    gchar name[64];
    g_snprintf(name, sizeof(name), "update-caps-%u-%u", pad_id, is_audio ? 1u : 0u);
    GstStructure *s;
    if (is_audio)
        s = gst_structure_new(name, "stream-id", G_TYPE_UINT, pad_id, "stream-id-str",
                              G_TYPE_STRING, stream_id, NULL);
    else {
        s = gst_structure_new(name, "stream-id", G_TYPE_UINT, pad_id, "stream-id-str",
                              G_TYPE_STRING, stream_id, "width-val", G_TYPE_UINT, width,
                              "height-val", G_TYPE_UINT, height, NULL);
        const GValue *rate = caps ? gst_structure_get_value(caps, "framerate") : NULL;
        if (rate)
            gst_structure_set_value(s, "frame-rate", rate);
    }
    return gst_event_new_custom((GstEventType)GST_NVEVENT_UPDATE_CAPS, s);
}
