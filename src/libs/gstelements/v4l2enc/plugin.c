/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "gstnvv4l2enc.h"

static gboolean plugin_init(GstPlugin *plugin)
{
    return gst_nv_v4l2_enc_register(plugin);
}

#ifndef PACKAGE
#define PACKAGE "mainstream"
#endif
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, nvv4l2enc,
                  "DeepStream-compatible nvv4l2h264/h265/h26xenc", plugin_init, "0.1", "BSD",
                  "mainstream", "https://github.com/grimen/mainstream")
