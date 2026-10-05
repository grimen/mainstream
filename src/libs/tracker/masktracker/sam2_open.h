/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Open SAM2 ONNX segmenter for MaskTracker (#466). */
#ifndef MAINSTREAM_MASKTRACKER_SAM2_OPEN_H
#define MAINSTREAM_MASKTRACKER_SAM2_OPEN_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Compile the three pinned graphs once when the acceptance env is set.
 * 0 = inactive (CPU / no model paths), 1 = ready, -1 = paths set but compile failed. */
int sam2_open_prepare(void);

/* 1 after a successful prepare with model paths set. */
int sam2_open_active(void);

/* Run encoder, memory, and decoder. Copy the decoder mask into bbox-sized
 * storage. 0 on success. */
int sam2_open_segment(float x, float y, float w, float h, float *mask, uint32_t allocated,
                      uint32_t *mw, uint32_t *mh);

#ifdef __cplusplus
}
#endif

#endif
