/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "gstnvurisrcbin.h"

static gboolean plugin_init(GstPlugin *plugin)
{
    return gst_nv_uri_src_bin_register(plugin);
}

#ifndef PACKAGE
#define PACKAGE "mainstream"
#endif
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, nvurisrcbin,
                  "DeepStream-compatible nvurisrcbin", plugin_init, "0.1", "BSD", "mainstream",
                  "https://github.com/grimen/mainstream")
