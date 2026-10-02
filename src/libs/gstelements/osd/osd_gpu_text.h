/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OSD_GPU_TEXT_H
#define OSD_GPU_TEXT_H

#include "osd_text.h"

#include <hip/hip_runtime.h>

#ifdef __cplusplus
extern "C" {
#endif

/* max_dst_w/h cover every blit's destination extent so the launch is not a fixed 60. */
void osd_gpu_blit_glyphs(unsigned char *dev_rgba, int w, int h, int pitch,
                         const unsigned char *dev_atlas, int atlas_w, int atlas_h,
                         const OsdTextBlit *dev_blits, int nblits, int max_dst_w, int max_dst_h,
                         hipStream_t stream);

#ifdef __cplusplus
}
#endif
#endif
