/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OSD_GPU_TEXT_H
#define OSD_GPU_TEXT_H

#include "osd_text.h"

#include <hip/hip_runtime.h>

#ifdef __cplusplus
extern "C" {
#endif

void osd_gpu_blit_glyphs(unsigned char *dev_rgba, int w, int h, int pitch,
                         const unsigned char *dev_atlas, int atlas_w, int atlas_h,
                         const OsdTextBlit *dev_blits, int nblits, hipStream_t stream);

#ifdef __cplusplus
}
#endif
#endif
