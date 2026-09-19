/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVINFER_H
#define GST_NVINFER_H

#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>

G_BEGIN_DECLS

#define GST_TYPE_NVINFER (gst_nvinfer_get_type())
G_DECLARE_FINAL_TYPE(GstNvInfer, gst_nvinfer, GST, NVINFER, GstBaseTransform)

gboolean gst_nvinfer_register(GstPlugin *plugin);

G_END_DECLS
#endif
