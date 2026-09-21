/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVOF_H
#define GST_NVOF_H

#include <gst/gst.h>
#include <gst/base/gstbasetransform.h>

G_BEGIN_DECLS

#define GST_TYPE_NVOF (gst_nvof_get_type())
G_DECLARE_FINAL_TYPE(GstNvOf, gst_nvof, GST, NVOF, GstBaseTransform)

gboolean gst_nvof_register(GstPlugin *plugin);

G_END_DECLS

#endif
