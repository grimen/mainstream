/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "cuda_runtime_api.h"

#include <string.h>

int cudaGetDeviceCount(int *count)
{
    if (count)
        *count = 1;
    return cudaSuccess;
}

const char *cudaGetErrorName(cudaError_t error)
{
    (void)error;
    return "cudaSuccess";
}

cudaError_t cudaGetLastError(void)
{
    return cudaSuccess;
}

cudaError_t cudaGetDevice(int *device)
{
    if (!device)
        return cudaErrorInvalidValue;
    *device = 0;
    return cudaSuccess;
}

cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device)
{
    (void)device;
    if (!prop)
        return cudaErrorInvalidValue;
    memset(prop, 0, sizeof(*prop));
    /* integrated=0 → unmodified test1 takes the x86_64 nveglglessink branch. */
    return cudaSuccess;
}
