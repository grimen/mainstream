/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * Link-time stand-in for the three stream-EOS helpers declared in
 * includes/gst-nvmessage.h, linked only into deepstream_test3_host (#282).
 * The runtime does not provide gst_nvmessage_* yet (DS ships them in the
 * closed libnvdsgst_helper; see src/libs/gstelements/mux/PORTING-NOTES.md),
 * so unmodified deepstream_test3_app.c, whose bus_call() prints "Got EOS
 * from stream %d", does not link without this file.
 *
 * Written from the header's documented behaviour only: an element message
 * carrying the stream id, recognised and parsed back. No runtime element
 * posts it, so the app never prints the line; the wrapper reports that.
 * Delete this file once gst_helper exports the family.
 */
#include "gst-nvmessage.h"

#define STANDIN_STREAM_EOS_NAME "mainstream-test3-standin-stream-eos"

GstMessage *gst_nvmessage_new_stream_eos(GstObject *obj, guint eos_stream_id)
{
    GstStructure *s =
        gst_structure_new(STANDIN_STREAM_EOS_NAME, "stream-id", G_TYPE_UINT, eos_stream_id, NULL);
    return gst_message_new_element(obj, s);
}

gboolean gst_nvmessage_is_stream_eos(GstMessage *message)
{
    return message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_ELEMENT &&
           gst_message_has_name(message, STANDIN_STREAM_EOS_NAME);
}

gboolean gst_nvmessage_parse_stream_eos(GstMessage *message, guint *eos_stream_id)
{
    if (!eos_stream_id || !gst_nvmessage_is_stream_eos(message))
        return FALSE;
    return gst_structure_get_uint(gst_message_get_structure(message), "stream-id", eos_stream_id);
}
