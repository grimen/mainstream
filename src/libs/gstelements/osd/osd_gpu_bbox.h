/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OSD_GPU_BBOX_H
#define OSD_GPU_BBOX_H

#include "osd_gpu.h"
#include <hip/hip_runtime.h>

hipError_t osd_gpu_draw_bbox(unsigned char *dev, int w, int h, int pitch, const OsdGpuRect *rect,
                             hipStream_t stream);

#endif
