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
/* GStreamer 1.26 deprecates the GQuark structure calls and resolves each quark
 * through the process-wide table; from there the name is passed directly.
 * Older releases look the field up by an interned quark. */
#if GST_CHECK_VERSION(1, 26, 0)
static inline const GValue *stream_id_value(GstMessage *message)
{
    return gst_structure_get_value(gst_message_get_structure(message), "stream-id");
}
#else
static gint stream_id_key;
#if defined(__GNUC__)
__attribute__((noinline, cold))
#endif
static GQuark stream_id_initialize(void)
{
    static gsize ready;
    if (g_once_init_enter(&ready)) {
        g_atomic_int_set(&stream_id_key, (gint)g_quark_from_string("stream-id"));
        g_once_init_leave(&ready, 1);
    }
    return (GQuark)g_atomic_int_get(&stream_id_key);
}
static inline const GValue *stream_id_value(GstMessage *message)
{
    GQuark key = (GQuark)g_atomic_int_get(&stream_id_key);
    if (G_UNLIKELY(!key))
        key = stream_id_initialize();
    return gst_structure_id_get_value(gst_message_get_structure(message), key);
}
#endif

GstMessage *gst_nvmessage_new_stream_eos(GstObject *obj, guint eos_stream_id)
{
    GstStructure *s =
        gst_structure_new(k_stream_eos, "stream-id", G_TYPE_UINT, eos_stream_id, NULL);
    return gst_message_new_element(obj, s);
}

static inline gboolean is_stream_eos(GstMessage *message)
{
    if (!message || GST_MESSAGE_TYPE(message) != GST_MESSAGE_ELEMENT)
        return FALSE;
    return gst_message_has_name(message, k_stream_eos);
}

gboolean gst_nvmessage_is_stream_eos(GstMessage *message)
{
    return is_stream_eos(message);
}

gboolean gst_nvmessage_parse_stream_eos(GstMessage *message, guint *eos_stream_id)
{
    if (!eos_stream_id || !is_stream_eos(message))
        return FALSE;
    const GValue *value = stream_id_value(message);
    if (!value || !G_VALUE_HOLDS_UINT(value))
        return FALSE;
    *eos_stream_id = g_value_get_uint(value);
    return TRUE;
}
