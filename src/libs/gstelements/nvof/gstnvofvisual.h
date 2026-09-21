/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVOFVISUAL_H
#define GST_NVOFVISUAL_H

#include <gst/gst.h>
#include <gst/base/gstbasetransform.h>

G_BEGIN_DECLS

#define GST_TYPE_NVOFVISUAL (gst_nvofvisual_get_type())
G_DECLARE_FINAL_TYPE(GstNvOfVisual, gst_nvofvisual, GST, NVOFVISUAL, GstBaseTransform)

gboolean gst_nvofvisual_register(GstPlugin *plugin);

G_END_DECLS

#endif
