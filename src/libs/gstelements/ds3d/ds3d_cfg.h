/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef DS3D_CFG_H
#define DS3D_CFG_H

#include <gst/gst.h>

G_BEGIN_DECLS

typedef enum { GST_NVDS3D_XFORM_IDENTITY = 0, GST_NVDS3D_XFORM_SCALE = 1 } GstNvDs3dXform;

typedef enum { GST_NVDS3D_MEM_CPU = 0, GST_NVDS3D_MEM_HIP = 1 } GstNvDs3dMem;

typedef struct {
    GstNvDs3dXform xform;
    gfloat scale;
    GstNvDs3dMem mem;
    guint gpu_id;
    gboolean force_sync; /* config_body.force_sync, default false */
    guint timeout_ms;    /* config_body.timeout milliseconds, default 33 */
    /* mainstream change (#458): portable ONNX path and the sample score gate. */
    gchar onnx_file[1024];
    gchar config_path[1024];
    gfloat score_thresh;
} GstNvDs3dCfg;

void gst_nvds3d_cfg_init(GstNvDs3dCfg *cfg);
gboolean gst_nvds3d_cfg_parse(const gchar *yaml, GstNvDs3dCfg *out);
gboolean gst_nvds3d_cfg_parse_file(const gchar *path, GstNvDs3dCfg *out);
/* mainstream change (#458): datamap PointPillars ONNX. FALSE leaves the buffer unchanged. */
gboolean gst_nvds3d_lidar_infer(GstBuffer *buf, const GstNvDs3dCfg *cfg);

G_END_DECLS

#endif
