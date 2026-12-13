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

/* Where a frame's points live (abi_frame.h memType()): host covers kCpu and
 * kCpuPinned, device is kGpuCuda on device dev_id (abi_frame.h devId()). */
typedef enum { GST_NVDS3D_POINTS_HOST = 0, GST_NVDS3D_POINTS_DEVICE = 1 } GstNvDs3dPointsMem;

/* stride is 3 for PointXYZ, 4 for LidarXYZI; x, y, z are the first three.
 * Returns FALSE when the points could not be processed. */
typedef gboolean (*GstNvDs3dPointsFn)(float *points, size_t npoints, guint stride,
                                      GstNvDs3dPointsMem mem, gint dev_id, gpointer user);

gboolean gst_nvds3d_buf_is_ds3d(GstBuffer *buf);
/* Calls fn for every host or device fp32 PointXYZ / LidarXYZI frame in the
 * buffer's datamap. FALSE when the buffer carries no datamap or fn failed
 * for a frame; every frame is still visited. */
gboolean gst_nvds3d_buf_foreach_points(GstBuffer *buf, GstNvDs3dPointsFn fn, gpointer user);
/* New DS3D buffer whose datamap holds every key of bufs[0..n) in order; a
 * later buffer's key replaces an earlier one. NULL on failure. */
GstBuffer *gst_nvds3d_buf_merge(GstBuffer *const *bufs, guint n);

G_END_DECLS

#endif
