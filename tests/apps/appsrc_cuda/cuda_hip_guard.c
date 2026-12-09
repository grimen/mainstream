/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#define __HIP_PLATFORM_AMD__ 1
#include <hip/hip_runtime_api.h>
#include "cuda_runtime_api.h"
#include <stdio.h>
#include <string.h>

static cudaError_t result(hipError_t error)
{
    if (error == hipSuccess)
        return cudaSuccess;
    fprintf(stderr, "APPSRC_CUDA_CUDA_FAIL: %s\n", hipGetErrorString(error));
    return cudaErrorUnknown;
}

cudaError_t cudaGetDevice(int *device)
{
    return result(hipGetDevice(device));
}

cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device)
{
    hipDeviceProp_t hip_prop;
    if (!prop)
        return cudaErrorInvalidValue;
    hipError_t error = hipGetDeviceProperties(&hip_prop, device);
    if (error != hipSuccess)
        return result(error);
    memset(prop, 0, sizeof(*prop));
    memcpy(prop->name, hip_prop.name, sizeof(prop->name) - 1);
    prop->integrated = hip_prop.integrated;
    fprintf(stderr, "APPSRC_CUDA_DEVICE: name=%s integrated=%d id=%d\n", prop->name,
            prop->integrated, device);
    return cudaSuccess;
}

cudaError_t cudaMalloc(void **pointer, size_t bytes)
{
    hipError_t error = hipMalloc(pointer, bytes);
    if (error != hipSuccess)
        return result(error);
    hipPointerAttribute_t attr;
    error = hipPointerGetAttributes(&attr, *pointer);
    if (error != hipSuccess || attr.type != hipMemoryTypeDevice) {
        fprintf(stderr, "APPSRC_CUDA_CUDA_FAIL: allocation is not device resident\n");
        hipFree(*pointer);
        *pointer = NULL;
        return cudaErrorUnknown;
    }
    fprintf(stderr, "APPSRC_CUDA_CUDA_DEVICE_ALLOC: %zu\n", bytes);
    return cudaSuccess;
}

cudaError_t cudaMemcpy(void *dst, const void *src, size_t bytes, cudaMemcpyKind kind)
{
    if (kind == cudaMemcpyDeviceToHost) {
        fprintf(stderr, "APPSRC_CUDA_CUDA_FAIL: device-to-host copy\n");
        return cudaErrorUnknown;
    }
    if (kind != cudaMemcpyHostToDevice && kind != cudaMemcpyDeviceToDevice) {
        fprintf(stderr, "APPSRC_CUDA_CUDA_FAIL: unsupported copy kind %d\n", (int)kind);
        return cudaErrorUnknown;
    }
    if (kind == cudaMemcpyHostToDevice)
        fprintf(stderr, "APPSRC_CUDA_CUDA_H2D: %zu\n", bytes);
    return result(hipMemcpy(dst, src, bytes,
                            kind == cudaMemcpyHostToDevice ? hipMemcpyHostToDevice
                                                           : hipMemcpyDeviceToDevice));
}

cudaError_t cudaFree(void *pointer)
{
    return result(hipFree(pointer));
}
