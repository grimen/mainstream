/* SPDX-License-Identifier: Apache-2.0 */
#include "nvinfer_yolo_gpu.h"
#include <limits.h>
#include <string.h>

int nvinfer_yolo_gpu_layout(const ProviderTensor *out, unsigned actual_batch, unsigned classes,
                            unsigned width, unsigned height, NvInferYoloGpuSpec *spec)
{
    if (!out || !spec || !out->ptr || !out->device || out->data_type != NV_PROV_FLOAT ||
        !out->shape || out->shape_len != 3 || !actual_batch || !classes || !width || !height ||
        actual_batch > NVINFER_YOLO_GPU_MAX_BATCH || classes > NVINFER_YOLO_GPU_MAX_CLASSES ||
        out->shape[0] < actual_batch || out->shape[0] > UINT32_MAX || classes > INT_MAX - 4 ||
        out->shape[1] != (int64_t)classes + 4 || out->shape[2] <= 0 || out->shape[2] > INT_MAX)
        return 0;
    uint64_t anchors = (uint64_t)out->shape[2];
    uint64_t stride = ((uint64_t)classes + 4) * anchors;
    if (stride > SIZE_MAX / sizeof(float) / (uint64_t)out->shape[0] ||
        /* Bound private scratch, never truncate detections. Larger outputs use CPU. */
        (uint64_t)actual_batch * anchors > (64u * 1024u * 1024u) / sizeof(NvInferYoloGpuBox))
        return 0;
    if (out->strides && (out->strides[2] != 1 || out->strides[1] != (int64_t)anchors ||
                         out->strides[0] != (int64_t)stride))
        return 0;
    *spec = (NvInferYoloGpuSpec){actual_batch, classes, (uint32_t)anchors, width, height};
    return 1;
}

#ifndef MAINSTREAM_HAVE_HIP
int nvinfer_yolo_gpu_prepare(NvInferYoloGpu **state, const NvInferYoloGpuSpec *spec,
                             const float *thresholds)
{
    (void)state;
    (void)spec;
    (void)thresholds;
    return 0;
}
int nvinfer_yolo_gpu_decode(NvInferYoloGpu *state, const float *device,
                            const NvInferYoloGpuSpec *spec, const NvInferYoloGpuBox **boxes,
                            const uint32_t **counts)
{
    (void)state;
    (void)device;
    (void)spec;
    if (boxes)
        *boxes = NULL;
    if (counts)
        *counts = NULL;
    return 0;
}
int nvinfer_yolo_gpu_pending(const NvInferYoloGpu *state)
{
    (void)state;
    return 0;
}
int nvinfer_yolo_gpu_destroy(NvInferYoloGpu *state)
{
    (void)state;
    return 0;
}
#endif
