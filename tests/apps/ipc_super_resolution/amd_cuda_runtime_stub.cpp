// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// The IPC app queries a CUDA device before it builds the fakesink pipeline.
// The SR custom library allocates a Y scratch buffer and may copy device
// tensors. Both stay off the real HIP device; nvinfer owns inference.
#include "cuda_runtime_api.h"

#include <string.h>

extern "C" cudaError_t cudaGetDevice(int *device)
{
    if (!device)
        return 1;
    *device = 0;
    return cudaSuccess;
}

extern "C" cudaError_t cudaGetDeviceProperties(cudaDeviceProp *prop, int device)
{
    (void)device;
    if (!prop)
        return 1;
    memset(prop, 0, sizeof(*prop));
    return cudaSuccess;
}

extern "C" cudaError_t cudaMalloc(void **devPtr, size_t size)
{
    (void)size;
    if (!devPtr)
        return 1;
    *devPtr = NULL;
    return 1;
}

extern "C" cudaError_t cudaFree(void *devPtr)
{
    (void)devPtr;
    return cudaSuccess;
}

extern "C" cudaError_t cudaDeviceSynchronize(void)
{
    return cudaSuccess;
}

extern "C" cudaError_t cudaMemcpy(void *dst, const void *src, size_t n, int kind)
{
    (void)dst;
    (void)src;
    (void)n;
    (void)kind;
    return cudaSuccess;
}
