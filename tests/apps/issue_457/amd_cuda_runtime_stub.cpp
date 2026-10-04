// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
// The action app calls cudaGetDevice before the pipeline exists. Keep that
// call off the HIP device; nvinfer owns the 7900 XT context.
#include "cuda_runtime_api.h"

#include <string.h>

extern "C" int cudaGetDevice(int *device)
{
    if (!device)
        return 1;
    *device = 0;
    return 0;
}

extern "C" int cudaGetDeviceProperties(struct cudaDeviceProp *properties, int device)
{
    (void)device;
    if (!properties)
        return 1;
    memset(properties, 0, sizeof(*properties));
    return 0;
}
