/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "gstnvds3dfilter.h"

static gboolean plugin_init(GstPlugin *plugin)
{
    return gst_nvds3d_register(plugin);
}

#ifndef PACKAGE
#define PACKAGE "mainstream"
#endif
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, nvds3d,
                  "DeepStream-compatible nvds3dfilter / nvds3dbridge / nvds3dmixer", plugin_init,
                  "0.1", "BSD", "mainstream", "https://github.com/grimen/mainstream")
