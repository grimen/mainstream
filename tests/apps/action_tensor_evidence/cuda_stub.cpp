/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#include "cuda_runtime_api.h"

int cudaGetDevice(int *device)
{
    if (device)
        *device = 0;
    return 0;
}

int cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device)
{
    (void)device;
    if (!prop)
        return 1;
    prop->integrated = 0;
    return 0;
}
