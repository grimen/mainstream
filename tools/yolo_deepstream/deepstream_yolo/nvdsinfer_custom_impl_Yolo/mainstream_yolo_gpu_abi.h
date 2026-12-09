/* SPDX-License-Identifier: Apache-2.0 */
/* Private opt-in; this is not part of the frozen NVIDIA parser ABI. */
#ifndef MAINSTREAM_YOLO_GPU_ABI_H
#define MAINSTREAM_YOLO_GPU_ABI_H
#include <stdint.h>
#define MAINSTREAM_YOLO_GPU_CHANNEL_MAJOR_V1 UINT32_C(0x594f4c31)
/* An optional library export accepts the selected callback address and
 * advertises canonical channel-major YOLOv11 pre-NMS decode semantics.
 * Absence, a different callback, or an unknown value keeps CPU dispatch.
 * Canonical decode preserves anchor order, first-class ties, >= per-class
 * thresholds, clipping and the one-pixel minimum size. Non-finite inputs
 * require the original CPU callback. Clustering/attachment remain unchanged.
 * The runtime trusts the answer and may never call an advertised callback:
 * a library whose callback differs from the canonical decode in any way
 * (extra filter, other clamp) must not export the query, and an edit to an
 * advertised callback must remove it, or the edit silently has no effect. */
typedef uint32_t (*MainstreamYoloGpuAbiQuery)(void *selected_callback);
#endif
