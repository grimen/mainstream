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
