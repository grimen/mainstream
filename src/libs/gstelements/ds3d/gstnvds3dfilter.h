/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVDS3DFILTER_H
#define GST_NVDS3DFILTER_H

#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>

G_BEGIN_DECLS

#define GST_TYPE_NVDS3DFILTER (gst_nvds3dfilter_get_type())
G_DECLARE_FINAL_TYPE(GstNvDs3dFilter, gst_nvds3dfilter, GST, NVDS3DFILTER, GstBaseTransform)

/* Factory names from includes/ds3d/gst/nvds3d_pipeline_context.h (read-only). */
gboolean gst_nvds3d_register(GstPlugin *plugin);

G_END_DECLS

#endif
