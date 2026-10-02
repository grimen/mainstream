/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef DEWARPER_CFG_H
#define DEWARPER_CFG_H

#include <gst/gst.h>
#include "nvds_dewarper_meta.h"
#include "dewarper_proj.h"

G_BEGIN_DECLS

#define DEWARP_MAX_SURFACES MAX_DEWARPED_VIEWS

typedef struct DewarpSurface {
    guint projection_type;
    guint surface_index;
    guint id;
    guint width;
    guint height;
    gfloat top_angle;
    gfloat bottom_angle;
    gfloat pitch;
    gfloat yaw;
    gfloat roll;
    gfloat src_fx;
    gfloat src_fy;
    gboolean has_src_f;
    gfloat src_cx;
    gfloat src_cy;
    gboolean has_src_cx;
    gboolean has_src_cy;
    gfloat src_fov;
    gfloat dist[5];
    gchar rot_axes[4];
    gfloat control;
    guint address_mode;
    gfloat rot_matrix[9];
    gboolean rot_matrix_valid;
    gfloat dst_fx;
    gfloat dst_fy;
    gboolean has_dst_f;
    gfloat dst_cx;
    gfloat dst_cy;
    gboolean has_dst_pp;
    gboolean valid;
} DewarpSurface;

typedef struct DewarpConfig {
    guint output_width;
    guint output_height;
    guint num_batch_buffers;
    guint dump_frames;
    gint cuda_memory_type;
    DewarpSurface surfaces[DEWARP_MAX_SURFACES];
    guint n_surfaces;
} DewarpConfig;

void gst_nv_dewarper_cfg_init(DewarpConfig *cfg);
gboolean gst_nv_dewarper_cfg_parse(const gchar *path, DewarpConfig *cfg);
/* FALSE for ids outside NvDsSurfaceType 1..18. Does not alias those to perspective. */
gboolean gst_nv_dewarper_models_from_type(guint t, int *src_m, int *dst_m);
void gst_nv_dewarper_make_rotation(const char *axes, float pitch, float yaw, float roll,
                                   float R[9]);
gboolean gst_nv_dewarper_fill_job(const DewarpSurface *s, int src_w, int src_h, int dst_w,
                                  int dst_h, DewarpJob *j);

G_END_DECLS

#endif
