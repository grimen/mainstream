/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVDSOSD_H
#define GST_NVDSOSD_H

#include <gst/gst.h>
#include <gst/video/gstvideofilter.h>

G_BEGIN_DECLS

#define GST_TYPE_NVDSOSD (gst_nvds_osd_get_type())
G_DECLARE_FINAL_TYPE(GstNvDsOsd, gst_nvds_osd, GST, NVDSOSD, GstVideoFilter)

gboolean gst_nvds_osd_register(GstPlugin *plugin);

G_END_DECLS
#endif
