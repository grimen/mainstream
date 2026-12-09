/* SPDX-License-Identifier: Apache-2.0 */
#include "nvinfer_yolo_gpu.h"
#include <hip/hip_runtime.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

struct NvInferYoloGpu {
    hipStream_t stream;
    NvInferYoloGpuBox *device_boxes, *host_boxes;
    uint32_t *device_counts, *host_counts;
    float *device_thresholds, *thresholds;
    uint32_t batch, anchors, classes;
    bool pending, broken;
};

__global__ static void decode(const float *data, NvInferYoloGpuSpec spec, const float *thresholds,
                              NvInferYoloGpuBox *boxes, uint32_t *counts)
{
    unsigned a = blockIdx.x * blockDim.x + threadIdx.x;
    unsigned b = blockIdx.y;
    if (a >= spec.anchors)
        return;
    const float *sample = data + (size_t)b * (spec.classes + 4) * spec.anchors;
    float cx = sample[a], cy = sample[spec.anchors + a];
    float w = sample[(size_t)2 * spec.anchors + a], h = sample[(size_t)3 * spec.anchors + a];
    bool finite = isfinite(cx) && isfinite(cy) && isfinite(w) && isfinite(h);
    float probability = 0.f;
    unsigned cls = 0;
    for (unsigned c = 0; c < spec.classes; ++c) {
        float p = sample[(size_t)(4 + c) * spec.anchors + a];
        finite = finite && isfinite(p);
        if (p > probability) {
            probability = p;
            cls = c;
        }
    }
    float x1 = cx - w * .5f, y1 = cy - h * .5f;
    float x2 = cx + w * .5f, y2 = cy + h * .5f;
    finite = finite && isfinite(x1) && isfinite(y1) && isfinite(x2) && isfinite(y2);
    if (!finite) {
        atomicExch(counts + spec.batch, 1u);
        return;
    }
    if (probability < thresholds[cls])
        return;
    x1 = fmaxf(0.f, fminf((float)spec.width, x1));
    y1 = fmaxf(0.f, fminf((float)spec.height, y1));
    x2 = fmaxf(0.f, fminf((float)spec.width, x2));
    y2 = fmaxf(0.f, fminf((float)spec.height, y2));
    if (x2 - x1 < 1.f || y2 - y1 < 1.f)
        return;
    unsigned i = atomicAdd(counts + b, 1u);
    boxes[(size_t)b * spec.anchors + i] = {a, cls, probability, x1, y1, x2 - x1, y2 - y1};
}

int nvinfer_yolo_gpu_pending(const NvInferYoloGpu *state)
{
    return state && state->pending;
}

int nvinfer_yolo_gpu_destroy(NvInferYoloGpu *state)
{
    if (!state)
        return 0;
    if (state->pending && hipStreamSynchronize(state->stream) != hipSuccess)
        return -1;
    if (state->stream)
        (void)hipStreamDestroy(state->stream);
    if (state->device_boxes)
        (void)hipFree(state->device_boxes);
    if (state->device_counts)
        (void)hipFree(state->device_counts);
    if (state->device_thresholds)
        (void)hipFree(state->device_thresholds);
    if (state->host_boxes)
        (void)hipHostFree(state->host_boxes);
    if (state->host_counts)
        (void)hipHostFree(state->host_counts);
    free(state->thresholds);
    free(state);
    return 0;
}

int nvinfer_yolo_gpu_prepare(NvInferYoloGpu **state, const NvInferYoloGpuSpec *spec,
                             const float *thresholds)
{
    if (!state || !spec || !thresholds || !spec->batch || !spec->anchors || !spec->classes ||
        !spec->width || !spec->height || spec->classes > NVINFER_YOLO_GPU_MAX_CLASSES ||
        spec->batch > NVINFER_YOLO_GPU_MAX_BATCH ||
        (uint64_t)spec->batch * spec->anchors > (64u * 1024u * 1024u) / sizeof(NvInferYoloGpuBox))
        return 0;
    for (unsigned c = 0; c < spec->classes; ++c)
        if (!std::isfinite(thresholds[c]))
            return 0;
    if (*state && ((*state)->broken || (*state)->pending))
        return -1;
    if (*state && (*state)->batch >= spec->batch && (*state)->anchors == spec->anchors &&
        (*state)->classes == spec->classes &&
        !memcmp((*state)->thresholds, thresholds, spec->classes * sizeof(float)))
        return 1;
    auto *next = (NvInferYoloGpu *)calloc(1, sizeof(NvInferYoloGpu));
    if (!next)
        return -1;
    next->batch = spec->batch;
    next->anchors = spec->anchors;
    next->classes = spec->classes;
    size_t box_bytes = (size_t)spec->batch * spec->anchors * sizeof(NvInferYoloGpuBox);
    size_t count_bytes = ((size_t)spec->batch + 1) * sizeof(uint32_t);
    size_t threshold_bytes = (size_t)spec->classes * sizeof(float);
    next->thresholds = (float *)malloc(threshold_bytes);
    if (!next->thresholds ||
        hipStreamCreateWithFlags(&next->stream, hipStreamNonBlocking) != hipSuccess ||
        hipMalloc(&next->device_boxes, box_bytes) != hipSuccess ||
        hipMalloc(&next->device_counts, count_bytes) != hipSuccess ||
        hipMalloc(&next->device_thresholds, threshold_bytes) != hipSuccess ||
        hipHostMalloc(&next->host_boxes, box_bytes, hipHostMallocDefault) != hipSuccess ||
        hipHostMalloc(&next->host_counts, count_bytes, hipHostMallocDefault) != hipSuccess ||
        hipMemcpy(next->device_thresholds, thresholds, threshold_bytes, hipMemcpyHostToDevice) !=
            hipSuccess) {
        (void)nvinfer_yolo_gpu_destroy(next);
        /* The caller recovers on the CPU parser: leave no sticky error for the
         * next kernel-launch check on this thread. */
        (void)hipGetLastError();
        return -1;
    }
    memcpy(next->thresholds, thresholds, threshold_bytes);
    if (nvinfer_yolo_gpu_destroy(*state) != 0) {
        (void)nvinfer_yolo_gpu_destroy(next);
        return -1;
    }
    *state = next;
    return 1;
}

int nvinfer_yolo_gpu_decode(NvInferYoloGpu *state, const float *device,
                            const NvInferYoloGpuSpec *spec, const NvInferYoloGpuBox **boxes,
                            const uint32_t **counts)
{
    if (boxes)
        *boxes = nullptr;
    if (counts)
        *counts = nullptr;
    if (!state || !spec || !device || !boxes || !counts || state->broken || state->pending ||
        !spec->batch || spec->batch > state->batch || spec->anchors != state->anchors ||
        spec->classes != state->classes || !spec->width || !spec->height)
        return -1;
    size_t count_bytes = ((size_t)spec->batch + 1) * sizeof(uint32_t);
    state->pending = true;
    if (hipMemsetAsync(state->device_counts, 0, count_bytes, state->stream) != hipSuccess)
        goto failed;
    /* A tolerated error from an earlier HIP call on this thread must not make
     * this launch appear to fail and poison the engine. */
    (void)hipGetLastError();
    hipLaunchKernelGGL(decode, dim3((spec->anchors + 255) / 256, spec->batch), dim3(256), 0,
                       state->stream, device, *spec, state->device_thresholds, state->device_boxes,
                       state->device_counts);
    if (hipGetLastError() != hipSuccess ||
        hipMemcpyAsync(state->host_counts, state->device_counts, count_bytes, hipMemcpyDeviceToHost,
                       state->stream) != hipSuccess ||
        hipStreamSynchronize(state->stream) != hipSuccess)
        goto failed;
    state->pending = false;
    if (state->host_counts[spec->batch])
        return 0;
    for (unsigned b = 0; b < spec->batch; ++b) {
        if (state->host_counts[b] > spec->anchors)
            goto failed;
        size_t bytes = state->host_counts[b] * sizeof(NvInferYoloGpuBox);
        if (!bytes)
            continue;
        state->pending = true;
        if (hipMemcpyAsync(state->host_boxes + (size_t)b * spec->anchors,
                           state->device_boxes + (size_t)b * spec->anchors, bytes,
                           hipMemcpyDeviceToHost, state->stream) != hipSuccess)
            goto failed;
    }
    if (state->pending && hipStreamSynchronize(state->stream) != hipSuccess)
        goto failed;
    state->pending = false;
    for (unsigned b = 0; b < spec->batch; ++b) {
        auto *first = state->host_boxes + (size_t)b * spec->anchors;
        std::sort(first, first + state->host_counts[b],
                  [](const NvInferYoloGpuBox &a, const NvInferYoloGpuBox &b) {
                      return a.anchor < b.anchor;
                  });
    }
    *boxes = state->host_boxes;
    *counts = state->host_counts;
    return 1;
failed:
    if (hipStreamSynchronize(state->stream) == hipSuccess)
        state->pending = false;
    state->broken = true;
    return -1;
}
