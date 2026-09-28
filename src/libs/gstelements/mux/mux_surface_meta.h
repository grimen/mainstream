/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef MAINSTREAM_MUX_SURFACE_META_H
#define MAINSTREAM_MUX_SURFACE_META_H

#include <gst/gst.h>
#include "nvbufsurface.h"

/* Private in-process metadata shared by the mux and portable consumers.
 * A copied meta owns a surface reference independent of the pooled GstBuffer. */
typedef struct {
    GstMeta meta;
    NvBufSurface *surf;
    gboolean owns_ref;
} GstNvMuxSurfaceMeta;

static inline NvBufSurface *gst_nv_mux_surface_meta_peek(GstBuffer *buffer)
{
    GType api = g_type_from_name("GstNvMuxSurfaceMetaAPI");
    GstNvMuxSurfaceMeta *meta =
        buffer && api ? (GstNvMuxSurfaceMeta *)gst_buffer_get_meta(buffer, api) : NULL;
    return meta ? meta->surf : NULL;
}

#endif
