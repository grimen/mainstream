/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Open includes/gst-nvmessage.h. Element message, same shape as the
 * nv-pad-* events in nvevent.c: one guint payload.
 * Structure name is "nv-stream-eos" and the field is "stream-id"
 * (the header's stream id). Callers use only the three functions.
 */
#include "gst-nvmessage.h"

static const char k_stream_eos[] = "nv-stream-eos";

GstMessage *gst_nvmessage_new_stream_eos(GstObject *obj, guint eos_stream_id)
{
    GstStructure *s =
        gst_structure_new(k_stream_eos, "stream-id", G_TYPE_UINT, eos_stream_id, NULL);
    return gst_message_new_element(obj, s);
}

gboolean gst_nvmessage_is_stream_eos(GstMessage *message)
{
    if (!message || GST_MESSAGE_TYPE(message) != GST_MESSAGE_ELEMENT)
        return FALSE;
    return gst_message_has_name(message, k_stream_eos);
}

gboolean gst_nvmessage_parse_stream_eos(GstMessage *message, guint *eos_stream_id)
{
    if (!eos_stream_id || !gst_nvmessage_is_stream_eos(message))
        return FALSE;
    return gst_structure_get_uint(gst_message_get_structure(message), "stream-id", eos_stream_id);
}
