/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef GST_NVVIDEOCONVERT_H
#define GST_NVVIDEOCONVERT_H

#include <gst/gst.h>
#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>

G_BEGIN_DECLS

#define GST_TYPE_NVVIDEOCONVERT (gst_nvvideoconvert_get_type())
G_DECLARE_FINAL_TYPE(GstNvVideoConvert, gst_nvvideoconvert, GST, NVVIDEOCONVERT, GstBaseTransform)

gboolean gst_nvvideoconvert_register(GstPlugin *plugin);

/* Crop parser — contract: "l:t:w:h"; empty / 0:0:0:0 = unset. */
typedef struct {
    gint left, top, width, height;
    gboolean set;
} GstNvCrop;

gboolean gst_nv_parse_crop(const gchar *s, GstNvCrop *out);

G_END_DECLS
#endif
