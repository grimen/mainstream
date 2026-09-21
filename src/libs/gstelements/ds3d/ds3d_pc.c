/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "ds3d_pc.h"

size_t gst_nvds3d_pc_npoints(gsize bytes)
{
    if (bytes < GST_NVDS3D_XYZ_STRIDE)
        return 0;
    return (size_t)(bytes / GST_NVDS3D_XYZ_STRIDE);
}

void gst_nvds3d_pc_scale(float *xyz, size_t npoints, float scale)
{
    size_t i, n;
    if (!xyz || npoints == 0)
        return;
    n = npoints * 3u;
    for (i = 0; i < n; i++)
        xyz[i] *= scale;
}
