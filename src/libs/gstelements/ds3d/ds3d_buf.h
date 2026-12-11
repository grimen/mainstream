/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * C access to the datamap a ds3d/datamap buffer carries (NvDs3DBuffer body
 * or datamap meta, includes/ds3d/gst/nvds3d_meta.h).
 */
#ifndef DS3D_BUF_H
#define DS3D_BUF_H

#include <gst/gst.h>
#include <stddef.h>

G_BEGIN_DECLS

/* stride is 3 for PointXYZ, 4 for LidarXYZI; x, y, z are the first three. */
typedef void (*GstNvDs3dPointsFn)(float *points, size_t npoints, guint stride, gpointer user);

gboolean gst_nvds3d_buf_is_ds3d(GstBuffer *buf);
/* Calls fn for every CPU fp32 PointXYZ / LidarXYZI frame in the buffer's
 * datamap. FALSE when the buffer carries no datamap. */
gboolean gst_nvds3d_buf_foreach_points(GstBuffer *buf, GstNvDs3dPointsFn fn, gpointer user);
/* New DS3D buffer whose datamap holds every key of bufs[0..n) in order; a
 * later buffer's key replaces an earlier one. NULL on failure. */
GstBuffer *gst_nvds3d_buf_merge(GstBuffer *const *bufs, guint n);

G_END_DECLS

#endif
