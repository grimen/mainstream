/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVSTREAMMUX_H
#define GST_NVSTREAMMUX_H

#include <gst/gst.h>
#include <gst/video/video.h>

G_BEGIN_DECLS

#define GST_TYPE_NVSTREAMMUX (gst_nvstreammux_get_type())
G_DECLARE_FINAL_TYPE(GstNvStreamMux, gst_nvstreammux, GST, NVSTREAMMUX, GstElement)

gboolean gst_nvstreammux_register(GstPlugin *plugin);
gboolean gst_nvmultistream_register(GstPlugin *plugin);

G_END_DECLS
#endif
