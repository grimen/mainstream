/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef OF_VISUAL_H
#define OF_VISUAL_H

#include "nvds_opticalflow_meta.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void of_visual_rgba(const NvDsOpticalFlowMeta *of, uint8_t *rgba, int w, int h, int pitch);

#ifdef __cplusplus
}
#endif

#endif
