/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVINFERSERVER_H
#define GST_NVINFERSERVER_H

#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>

G_BEGIN_DECLS

#define GST_TYPE_NVINFERSERVER (gst_nvinferserver_get_type())
G_DECLARE_FINAL_TYPE(GstNvInferServer, gst_nvinferserver, GST, NVINFERSERVER, GstBaseTransform)

gboolean gst_nvinferserver_register(GstPlugin *plugin);

G_END_DECLS
#endif
