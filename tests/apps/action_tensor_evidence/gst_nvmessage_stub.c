/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* File sources end on GST_MESSAGE_EOS. The stream-eos helper is only used
 * for demux, and this tree does not ship nvdsgst_helper. */
#include "gst-nvmessage.h"

gboolean gst_nvmessage_is_stream_eos(GstMessage *message)
{
    (void)message;
    return FALSE;
}

gboolean gst_nvmessage_parse_stream_eos(GstMessage *message, guint *eos_stream_id)
{
    (void)message;
    (void)eos_stream_id;
    return FALSE;
}
