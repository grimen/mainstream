/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 */
#include "cuda_runtime_api.h"

cudaError_t cudaGetDevice(int *device)
{
    if (device)
        *device = 0;
    return cudaSuccess;
}

cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *properties, int device)
{
    (void)device;
    if (properties)
        properties->integrated = 0;
    return cudaSuccess;
}
