/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OF_CPU_H
#define OF_CPU_H

#include "nvds_opticalflow_meta.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* DS gst-nvof grid-size=0 is 4×4 blocks. Flow is S10.5 (divide by 32). */
#define OF_GRID_PX 4
#define OF_S105_SCALE 32.0f

void of_gray_rgba(const uint8_t *rgba, int w, int h, int pitch, uint8_t *gray, int gpitch);
void of_gray_nv12(const uint8_t *y, int w, int h, int ypitch, uint8_t *gray, int gpitch);

/* Dense 4×4-grid flow. preset 0/1 = block-match (FAST/MEDIUM radius);
 * preset 2 = Farneback polynomial expansion averaged onto the grid. */
void of_flow_cpu(const uint8_t *prev, const uint8_t *curr, int w, int h, int pitch, int preset,
                 NvOFFlowVector *mv, unsigned int *cost, unsigned rows, unsigned cols);

#ifdef __cplusplus
}
#endif

#endif
