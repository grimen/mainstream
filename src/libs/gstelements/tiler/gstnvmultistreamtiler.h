/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVMULTISTREAMTILER_H
#define GST_NVMULTISTREAMTILER_H

#include <gst/gst.h>
#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>

G_BEGIN_DECLS

#define GST_TYPE_NVMULTISTREAMTILER (gst_nvmultistreamtiler_get_type())
G_DECLARE_FINAL_TYPE(GstNvMultiStreamTiler, gst_nvmultistreamtiler, GST, NVMULTISTREAMTILER,
                     GstBaseTransform)

gboolean gst_nvmultistreamtiler_register(GstPlugin *plugin);

G_END_DECLS
#endif
