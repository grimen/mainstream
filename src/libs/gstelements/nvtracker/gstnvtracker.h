/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVTRACKER_H
#define GST_NVTRACKER_H

#include <gst/base/gstbasetransform.h>
#include <gst/gst.h>

G_BEGIN_DECLS

#define GST_TYPE_NVTRACKER (gst_nv_tracker_get_type())
G_DECLARE_FINAL_TYPE(GstNvTracker, gst_nv_tracker, GST, NVTRACKER, GstBaseTransform)

gboolean gst_nvtracker_register(GstPlugin *plugin);

G_END_DECLS
#endif
