/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* The open gst-nvevent.h contract: source IDs on serialized downstream events. */
#include "gst-nvevent.h"

static GstEvent *source_event(GstEventType type, const char *name, guint source_id)
{
    return gst_event_new_custom(type,
                                gst_structure_new(name, "source-id", G_TYPE_UINT, source_id, NULL));
}

GstEvent *gst_nvevent_new_pad_added(guint source_id)
{
    return source_event((GstEventType)GST_NVEVENT_PAD_ADDED, "nv-pad-added", source_id);
}

GstEvent *gst_nvevent_new_pad_deleted(guint source_id)
{
    return source_event((GstEventType)GST_NVEVENT_PAD_DELETED, "nv-pad-deleted", source_id);
}

/* mainstream change (#462): the parallel-infer sample emits stream-reset
 * when a source restarts. */
GstEvent *gst_nvevent_new_stream_reset(guint source_id)
{
    return source_event((GstEventType)GST_NVEVENT_STREAM_RESET, "nv-stream-reset", source_id);
}

void gst_nvevent_parse_pad_added(GstEvent *event, guint *source_id)
{
    if (source_id)
        (void)gst_structure_get_uint(gst_event_get_structure(event), "source-id", source_id);
}

void gst_nvevent_parse_pad_deleted(GstEvent *event, guint *source_id)
{
    if (source_id)
        (void)gst_structure_get_uint(gst_event_get_structure(event), "source-id", source_id);
}

void gst_nvevent_parse_stream_reset(GstEvent *event, guint *source_id)
{
    if (source_id)
        (void)gst_structure_get_uint(gst_event_get_structure(event), "source-id", source_id);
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
    if (source_id)
        (void)gst_structure_get_uint(gst_event_get_structure(event), "source-id", source_id);
}

GstEvent *gst_nvevent_new_stream_start(guint source_id, gchar *stream_id)
{
    return gst_event_new_custom(
        (GstEventType)GST_NVEVENT_STREAM_START,
        gst_structure_new("nv-stream-start", "source-id", G_TYPE_UINT, source_id, "stream-id",
                          G_TYPE_STRING, stream_id, NULL));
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
