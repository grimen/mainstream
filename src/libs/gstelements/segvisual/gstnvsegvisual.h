/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVSEGVISUAL_H
#define GST_NVSEGVISUAL_H

#include <gst/gst.h>
#include <gst/video/gstvideofilter.h>

G_BEGIN_DECLS

#define GST_TYPE_NVSEGVISUAL (gst_nvsegvisual_get_type())
G_DECLARE_FINAL_TYPE(GstNvSegVisual, gst_nvsegvisual, GST, NVSEGVISUAL, GstVideoFilter)

gboolean gst_nvsegvisual_register(GstPlugin *plugin);

G_END_DECLS
#endif
