/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OSD_GPU_SHAPES_H
#define OSD_GPU_SHAPES_H

#include "osd_gpu.h"
#include <hip/hip_runtime.h>

hipError_t osd_gpu_draw_shape(unsigned char *dev, int w, int h, int pitch, const OsdGpuShape *shape,
                              hipStream_t stream);
hipError_t osd_gpu_draw_blur(unsigned char *dev, int w, int h, int pitch, const OsdGpuBlur *blur,
                             uint32_t *scratch, hipStream_t stream);

#endif
