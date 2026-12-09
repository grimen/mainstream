/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#define __HIP_PLATFORM_AMD__ 1
#include <hip/hip_runtime_api.h>
#include "cuda_runtime_api.h"

#include <stdio.h>
#include <string.h>

static cudaError_t failed(hipError_t error)
{
    if (error == hipSuccess)
        return cudaSuccess;
    fprintf(stderr, "FLOW_ANOMALY_HIP_FAIL: %s\n", hipGetErrorString(error));
    return cudaErrorUnknown;
}

cudaError_t cudaGetDevice(int *device)
{
    return failed(hipGetDevice(device));
}

cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device)
{
    hipDeviceProp_t hip_prop;
    hipError_t error;

    if (!prop)
        return cudaErrorInvalidValue;
    error = hipGetDeviceProperties(&hip_prop, device);
    if (error != hipSuccess)
        return failed(error);
    memset(prop, 0, sizeof(*prop));
    memcpy(prop->name, hip_prop.name, sizeof(prop->name) - 1);
    prop->integrated = hip_prop.integrated;
    fprintf(stderr,
            "FLOW_ANOMALY_HIP name=%s arch=%s pciBusID=%d pciDeviceID=%d integrated=%d device=%d\n",
            prop->name, hip_prop.gcnArchName, hip_prop.pciBusID, hip_prop.pciDeviceID,
            prop->integrated, device);
    fflush(stderr);
    return cudaSuccess;
}
