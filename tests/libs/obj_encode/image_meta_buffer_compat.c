/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include <gst/gst.h>
#include "mux_surface_meta.h"

gboolean mainstream_image_meta_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags)
{
    NvBufSurface *surface = gst_nv_mux_surface_meta_peek(buffer);
    if (!surface || !info || (flags & GST_MAP_WRITE))
        return FALSE;
    *info = (GstMapInfo)GST_MAP_INFO_INIT;
    info->data = (guint8 *)surface;
    info->size = sizeof(*surface);
    info->maxsize = sizeof(*surface);
    return TRUE;
}

void mainstream_image_meta_buffer_unmap(GstBuffer *buffer, GstMapInfo *info)
{
    (void)buffer;
    if (info)
        *info = (GstMapInfo)GST_MAP_INFO_INIT;
}
