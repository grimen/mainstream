/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "gstnvof.h"
#include "gstnvofvisual.h"

static gboolean plugin_init(GstPlugin *plugin)
{
    return gst_nvof_register(plugin) && gst_nvofvisual_register(plugin);
}

#ifndef PACKAGE
#define PACKAGE "mainstream"
#endif
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, nvof,
                  "DeepStream-compatible nvof / nvofvisual (HIP/CPU optical flow)", plugin_init,
                  "0.1", "BSD", "mainstream", "https://github.com/grimen/mainstream")
