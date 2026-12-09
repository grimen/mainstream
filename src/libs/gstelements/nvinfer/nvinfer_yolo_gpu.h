/* SPDX-License-Identifier: Apache-2.0 */
/* Private, optional reference-parser acceleration; no public ABI changes. */
#ifndef NVINFER_YOLO_GPU_H
#define NVINFER_YOLO_GPU_H
#include "provider.h"
#include <stddef.h>
#include <stdint.h>
#pragma GCC visibility push(hidden)
#ifdef __cplusplus
extern "C" {
#endif
typedef struct NvInferYoloGpu NvInferYoloGpu;
#define NVINFER_YOLO_GPU_MAX_BATCH 16u
#define NVINFER_YOLO_GPU_MAX_CLASSES 4096u
typedef struct {
    uint32_t batch, classes, anchors, width, height;
} NvInferYoloGpuSpec;
typedef struct {
    uint32_t anchor, class_id;
    float confidence, left, top, width, height;
} NvInferYoloGpuBox;
/* Only contiguous device FLOAT [B,4+C,A], B<=16, C<=4096, scratch<=64 MiB.
 * Returns 1 when supported, 0 to use the unchanged CPU parser. */
int nvinfer_yolo_gpu_layout(const ProviderTensor *out, unsigned actual_batch, unsigned classes,
                            unsigned width, unsigned height, NvInferYoloGpuSpec *spec);
/* Prepare outside capture. Reuses all storage for unchanged shapes/thresholds;
 * a larger batch or changed thresholds replace *state.
 * 1 ready, 0 unsupported, -1 device/allocation failure. A failed allocation
 * queues no work and leaves *state unchanged, so the caller may keep running
 * the CPU parser. A *state poisoned by a failed decode also returns -1. */
int nvinfer_yolo_gpu_prepare(NvInferYoloGpu **state, const NvInferYoloGpuSpec *spec,
                             const float *thresholds);
/* Synchronous: 1 decoded; 0 nonfinite input (CPU fallback); -1 HIP error.
 * Borrowed boxes are in anchor order, stride spec.anchors, counts per sample.
 * No provider output may be released while pending() is true after an error. */
int nvinfer_yolo_gpu_decode(NvInferYoloGpu *state, const float *device,
                            const NvInferYoloGpuSpec *spec, const NvInferYoloGpuBox **boxes,
                            const uint32_t **counts);
int nvinfer_yolo_gpu_pending(const NvInferYoloGpu *state);
/* -1 if pending work cannot retire: retain state and its provider context. */
int nvinfer_yolo_gpu_destroy(NvInferYoloGpu *state);
#ifdef __cplusplus
}
#endif
#pragma GCC visibility pop
#endif
