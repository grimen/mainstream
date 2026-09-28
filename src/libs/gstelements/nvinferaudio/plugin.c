/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "gstnvinferaudio.h"
#ifndef PACKAGE
#define PACKAGE "mainstream"
#endif
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, nvinferaudio,
                  "DeepStream-compatible nvinferaudio", gst_nvinferaudio_register, "0.1",
                  "Apache-2.0", "mainstream", "https://github.com/grimen/mainstream")
