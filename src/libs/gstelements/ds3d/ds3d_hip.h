/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef DS3D_HIP_H
#define DS3D_HIP_H

#include <gst/gst.h>
#include <stddef.h>

G_BEGIN_DECLS

gboolean gst_nvds3d_hip_available(void);
guint64 gst_nvds3d_hip_hits(void);
gboolean gst_nvds3d_hip_scale(float *xyz, size_t npoints, float scale, guint gpu_id);
/* Scales x, y, z of npoints device-resident points, stride floats apart, in
 * place on device dev_id. FALSE when the device or the kernel fails. */
gboolean gst_nvds3d_hip_scale_device(float *points, size_t npoints, guint stride, float scale,
                                     gint dev_id);

G_END_DECLS

#endif
