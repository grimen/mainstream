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
    fprintf(stderr, "IMAGE_DECODE_CUDA_FAIL: %s\n", hipGetErrorString(error));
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
    fprintf(stderr, "IMAGE_DECODE_DEVICE: name=%s integrated=%d id=%d\n", prop->name, prop->integrated,
            device);
    return cudaSuccess;
}
