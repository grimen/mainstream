/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OF_HIP_H
#define OF_HIP_H

#include <gst/gst.h>
#include "nvbufsurface.h"
#include "nvds_opticalflow_meta.h"

G_BEGIN_DECLS

gboolean gst_nv_of_hip_available(void);
guint64 gst_nv_of_hip_hits(void);
void gst_nv_of_hip_free(uint8_t **prev_gray_dev);

/* Device-resident gray + grid_px block-match into host mv/cost. Keeps *prev_gray_dev. */
gboolean gst_nv_of_hip_flow(NvBufSurface *surf, guint idx, guint gpu_id, int preset,
                            uint8_t **prev_gray_dev, int *pw, int *ph, NvOFFlowVector *mv,
                            unsigned int *cost, unsigned rows, unsigned cols, int grid_px);

G_END_DECLS

#endif
