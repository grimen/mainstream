/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef MAINSTREAM_TRANSFER_LEARNING_BUFFER_MAP_COMPAT_H
#define MAINSTREAM_TRANSFER_LEARNING_BUFFER_MAP_COMPAT_H

#include <gst/gst.h>

/* The unchanged transfer-learning probe maps a GstBuffer and reads the
 * pointer as NvBufSurface. The portable mux keeps that header in GstMeta.
 * This redirect applies only to deepstream_transfer_learning_app_main.cpp.
 * deepstream_app.c keeps the real gst_buffer_map. */
#ifdef __cplusplus
extern "C" {
#endif
gboolean mainstream_image_meta_buffer_map(GstBuffer *buffer, GstMapInfo *info, GstMapFlags flags);
void mainstream_image_meta_buffer_unmap(GstBuffer *buffer, GstMapInfo *info);
#ifdef __cplusplus
}
#endif

#define gst_buffer_map mainstream_image_meta_buffer_map
#define gst_buffer_unmap mainstream_image_meta_buffer_unmap

#endif
