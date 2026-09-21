/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef DS3D_PC_H
#define DS3D_PC_H

#include <gst/gst.h>
#include <stddef.h>

G_BEGIN_DECLS

#define GST_NVDS3D_XYZ_STRIDE ((gsize)(3u * sizeof(float)))

size_t gst_nvds3d_pc_npoints(gsize bytes);
void gst_nvds3d_pc_scale(float *xyz, size_t npoints, float scale);

G_END_DECLS

#endif
