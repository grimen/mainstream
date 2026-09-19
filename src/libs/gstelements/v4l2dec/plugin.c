/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "gstnvv4l2dec.h"

static gboolean plugin_init(GstPlugin *plugin)
{
    return gst_nv_v4l2_dec_register(plugin);
}

#ifndef PACKAGE
#define PACKAGE "mainstream"
#endif
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, nvv4l2dec,
                  "DeepStream-compatible nvv4l2decoder", plugin_init, "0.1", "BSD", "mainstream",
                  "https://github.com/grimen/mainstream")
