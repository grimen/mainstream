// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// The sample queries the CUDA device and may cudaMemcpy an output that nvinfer
// has already copied to the host. Inference itself runs inside the nvinfer plugin.
#include "cuda_runtime_api.h"

#include <string.h>

extern "C" cudaError_t cudaGetDevice(int *device)
{
    if (!device)
        return 1;
    *device = 0;
    return 0;
}

extern "C" cudaError_t cudaGetDeviceProperties(cudaDeviceProp *prop, int device)
{
    (void)device;
    if (!prop)
        return 1;
    memset(prop, 0, sizeof(*prop));
    return 0;
}

extern "C" cudaError_t cudaMemcpy(void *dst, const void *src, size_t n, int kind)
{
    (void)dst;
    (void)src;
    (void)n;
    (void)kind;
    return 0;
}
