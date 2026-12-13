/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef DS3D_PC_H
#define DS3D_PC_H

#include <gst/gst.h>
#include <stddef.h>

#include "ds3d_cfg.h"

G_BEGIN_DECLS

#define GST_NVDS3D_XYZ_STRIDE ((gsize)(3u * sizeof(float)))

size_t gst_nvds3d_pc_npoints(gsize bytes);
/* Scales x, y, z of points laid out stride floats apart (stride >= 3). */
void gst_nvds3d_pc_scale_strided(float *points, size_t npoints, guint stride, float scale);

/* Applies cfg's scale transform to buf: the point frames of its datamap
 * for a DS3D buffer, else the packed XYZ floats of its body. Device frames
 * are scaled in place on their own device. FALSE when the buffer cannot be
 * mapped, its DS3D datamap cannot be found, or a device scale failed. */
gboolean gst_nvds3d_scale_buffer(const GstNvDs3dCfg *cfg, GstBuffer *buf);

G_END_DECLS

#endif
