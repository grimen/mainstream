/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVBLENDER_H
#define GST_NVBLENDER_H

#include <gst/gst.h>

G_BEGIN_DECLS

#define GST_TYPE_NVBLENDER (gst_nvblender_get_type())
G_DECLARE_FINAL_TYPE(GstNvBlender, gst_nvblender, GST, NVBLENDER, GstElement)

gboolean gst_nvblender_register(GstPlugin *plugin);

G_END_DECLS
#endif
