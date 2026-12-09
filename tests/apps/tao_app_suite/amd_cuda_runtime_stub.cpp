/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* cudaGetDevice runs before the pipeline exists. Stay off the HIP device;
 * nvinfer owns the 7900 XT context. */
#include "cuda_runtime_api.h"

#include <string.h>

extern "C" int cudaGetDeviceCount(int *count)
{
    if (count)
        *count = 1;
    return cudaSuccess;
}

extern "C" const char *cudaGetErrorName(cudaError_t error)
{
    (void)error;
    return "cudaSuccess";
}

extern "C" const char *cudaGetErrorString(cudaError_t error)
{
    (void)error;
    return "cudaSuccess";
}

extern "C" cudaError_t cudaGetLastError(void)
{
    return cudaSuccess;
}

extern "C" cudaError_t cudaGetDevice(int *device)
{
    if (!device)
        return cudaErrorInvalidValue;
    *device = 0;
    return cudaSuccess;
}

extern "C" cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device)
{
    (void)device;
    if (!prop)
        return cudaErrorInvalidValue;
    memset(prop, 0, sizeof(*prop));
    memcpy(prop->name, "gfx1100", 8);
    return cudaSuccess;
}

extern "C" cudaError_t cudaMemcpy(void *dst, const void *src, size_t count, cudaMemcpyKind kind)
{
    if (kind == cudaMemcpyHostToHost && dst && src)
        memcpy(dst, src, count);
    (void)dst;
    (void)src;
    (void)count;
    return cudaSuccess;
}
