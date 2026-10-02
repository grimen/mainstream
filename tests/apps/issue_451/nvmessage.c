/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Open includes/gst-nvmessage.h. Same three functions as packet #640
 * (src/libs/gst_helper/nvmessage.c on PR #717). The unmodified image-decode
 * sample calls them from its bus watch. That helper change is not on
 * integration/v0.1 yet, so the sample links this copy. Drop it once #717
 * is merged.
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
