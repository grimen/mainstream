/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef NVDS_ROI_GATHER_H
#define NVDS_ROI_GATHER_H

#include <stdint.h>
#include "nvbufsurface.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct NvDsRoiBox {
    uint32_t left;
    uint32_t top;
    uint32_t width;
    uint32_t height;
} NvDsRoiBox;

/*
 * Crop each ROI from src[src_index], bilinear/nearest resize into dst[i]
 * (packed batch, network WxH). RGBA pitch-linear host or HIP device surfaces.
 * Pixel sampling is clamped to each crop's bounds. Returns 0 or -1.
 */
int nvds_roi_gather(NvBufSurface *src, uint32_t src_index, const NvDsRoiBox *rois,
                    uint32_t num_rois, NvBufSurface *dst, int bilinear);

#ifdef __cplusplus
}
#endif
#endif
