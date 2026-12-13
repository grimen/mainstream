/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "ds3d_pc.h"

#include "ds3d_buf.h"
#include "ds3d_hip.h"

size_t gst_nvds3d_pc_npoints(gsize bytes)
{
    if (bytes < GST_NVDS3D_XYZ_STRIDE)
        return 0;
    return (size_t)(bytes / GST_NVDS3D_XYZ_STRIDE);
}

void gst_nvds3d_pc_scale_strided(float *points, size_t npoints, guint stride, float scale)
{
    size_t i;
    if (!points || npoints == 0 || stride < 3)
        return;
    for (i = 0; i < npoints; i++) {
        float *p = points + i * stride;
        p[0] *= scale;
        p[1] *= scale;
        p[2] *= scale;
    }
}

static gboolean scale_points_cb(float *points, size_t npoints, guint stride, GstNvDs3dPointsMem mem,
                                gint dev_id, gpointer user)
{
    const GstNvDs3dCfg *cfg = user;
    gboolean hip_ok = FALSE;
    /* A device frame is scaled in place on the device it names: the host
     * cannot touch it, and copying it out would cost two transfers. */
    if (mem == GST_NVDS3D_POINTS_DEVICE)
        return gst_nvds3d_hip_scale_device(points, npoints, stride, cfg->scale, dev_id);
    /* The host-buffer HIP kernel takes packed XYZ only; LidarXYZI is scaled
     * on the host where the frame already lives. */
    if (stride == 3 && cfg->mem == GST_NVDS3D_MEM_HIP && gst_nvds3d_hip_available())
        hip_ok = gst_nvds3d_hip_scale(points, npoints, cfg->scale, cfg->gpu_id);
    if (!hip_ok)
        gst_nvds3d_pc_scale_strided(points, npoints, stride, cfg->scale);
    return TRUE;
}

gboolean gst_nvds3d_scale_buffer(const GstNvDs3dCfg *cfg, GstBuffer *buf)
{
    GstMapInfo map;
    if (!cfg || !buf || cfg->xform != GST_NVDS3D_XFORM_SCALE)
        return TRUE;
    /* An NvDs3DBuffer body is a header, not points: scale its datamap. */
    if (gst_nvds3d_buf_is_ds3d(buf))
        return gst_nvds3d_buf_foreach_points(buf, scale_points_cb, (gpointer)cfg);
    if (!gst_buffer_map(buf, &map, GST_MAP_READWRITE))
        return FALSE;
    scale_points_cb((float *)map.data, gst_nvds3d_pc_npoints(map.size), 3, GST_NVDS3D_POINTS_HOST,
                    0, (gpointer)cfg);
    gst_buffer_unmap(buf, &map);
    return TRUE;
}
