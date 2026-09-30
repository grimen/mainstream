/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OF_CPU_H
#define OF_CPU_H

#include "nvds_opticalflow_meta.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* DS gst-nvof grid-size 0/3/4 is 4×4; 1 and 2 are 1×1 and 2×2.
 * Flow is S10.5 (divide by 32). */
#define OF_GRID_PX 4
#define OF_S105_SCALE 32.0f

void of_gray_rgba(const uint8_t *rgba, int w, int h, int pitch, uint8_t *gray, int gpitch);
void of_gray_nv12(const uint8_t *y, int w, int h, int ypitch, uint8_t *gray, int gpitch);

/* Dense grid flow. grid_px is the block (1, 2, or 4). preset 0/1 = block-match
 * (FAST/MEDIUM radius); preset 2 = Farneback averaged onto that block. */
void of_flow_cpu(const uint8_t *prev, const uint8_t *curr, int w, int h, int pitch, int preset,
                 NvOFFlowVector *mv, unsigned int *cost, unsigned rows, unsigned cols, int grid_px);

#ifdef __cplusplus
}
#endif

#endif
