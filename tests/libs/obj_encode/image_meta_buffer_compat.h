/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef MAINSTREAM_IMAGE_META_BUFFER_COMPAT_H
#define MAINSTREAM_IMAGE_META_BUFFER_COMPAT_H

#include <gst/gst.h>

gboolean mainstream_image_meta_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags);
void mainstream_image_meta_buffer_unmap(GstBuffer *buffer, GstMapInfo *info);

/* The unchanged sample expects gst_buffer_map to return an NvBufSurface
 * header. The portable mux keeps video pixels in GstMemory and that header
 * in GstMeta; redirect only this sample's two probe calls. */
#define gst_buffer_map mainstream_image_meta_buffer_map
#define gst_buffer_unmap mainstream_image_meta_buffer_unmap

#endif
