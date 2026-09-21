/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVDEWARPER_H
#define GST_NVDEWARPER_H

#include <gst/gst.h>
#include <gst/base/gstbasetransform.h>

G_BEGIN_DECLS

#define GST_TYPE_NVDEWARPER (gst_nvdewarper_get_type())
G_DECLARE_FINAL_TYPE(GstNvDewarper, gst_nvdewarper, GST, NVDEWARPER, GstBaseTransform)

gboolean gst_nvdewarper_register(GstPlugin *plugin);

G_END_DECLS

#endif
