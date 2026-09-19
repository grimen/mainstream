/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVSTREAMDEMUX_H
#define GST_NVSTREAMDEMUX_H

#include <gst/gst.h>

G_BEGIN_DECLS

#define GST_TYPE_NVSTREAMDEMUX (gst_nvstreamdemux_get_type())
G_DECLARE_FINAL_TYPE(GstNvStreamDemux, gst_nvstreamdemux, GST, NVSTREAMDEMUX, GstElement)

gboolean gst_nvstreamdemux_register(GstPlugin *plugin);

G_END_DECLS
#endif
