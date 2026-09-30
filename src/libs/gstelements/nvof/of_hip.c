/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "of_hip.h"

#ifndef MAINSTREAM_HAVE_HIP
gboolean gst_nv_of_hip_available(void)
{
    return FALSE;
}

guint64 gst_nv_of_hip_hits(void)
{
    return 0;
}

void gst_nv_of_hip_free(uint8_t **prev_gray_dev)
{
    if (prev_gray_dev)
        *prev_gray_dev = NULL;
}

gboolean gst_nv_of_hip_flow(NvBufSurface *surf, guint idx, guint gpu_id, int preset,
                            uint8_t **prev_gray_dev, int *pw, int *ph, NvOFFlowVector *mv,
                            unsigned int *cost, unsigned rows, unsigned cols, int grid_px)
{
    (void)surf;
    (void)idx;
    (void)gpu_id;
    (void)preset;
    (void)prev_gray_dev;
    (void)pw;
    (void)ph;
    (void)mv;
    (void)cost;
    (void)rows;
    (void)cols;
    (void)grid_px;
    return FALSE;
}
#endif
