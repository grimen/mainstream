/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef MAINSTREAM_GST_NVINFERAUDIO_H
#define MAINSTREAM_GST_NVINFERAUDIO_H
#include <gst/base/gstbasetransform.h>
G_BEGIN_DECLS
#define GST_TYPE_NVINFERAUDIO (gst_nvinferaudio_get_type())
G_DECLARE_FINAL_TYPE(GstNvInferAudio, gst_nvinferaudio, GST, NVINFERAUDIO, GstBaseTransform)
gboolean gst_nvinferaudio_register(GstPlugin *plugin);
G_END_DECLS
#endif
