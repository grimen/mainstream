// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
/* HIP stand-in for the two CUDA calls the unmodified can app makes at init.
 * Compiled with /opt/rocm/include only. The app translation units see the
 * local cuda_runtime_api.h stub and must not see ROCm's CUDA headers. */
#define __HIP_PLATFORM_AMD__ 1
#include <hip/hip_runtime_api.h>
#include <cstdio>
#include <cstring>

struct cudaDeviceProp {
    char name[256];
    int integrated;
};

extern "C" int cudaGetDevice(int *device)
{
    int id = 0;
    if (hipGetDevice(&id) != hipSuccess)
        return 1;
    if (device)
        *device = id;
    return 0;
}

extern "C" int cudaGetDeviceProperties(cudaDeviceProp *prop, int device)
{
    hipDeviceProp_t hip_prop;
    if (!prop || hipGetDeviceProperties(&hip_prop, device) != hipSuccess) {
        std::fprintf(stderr, "CAN_ORIENTATION_CUDA_FAIL: hipGetDeviceProperties\n");
        return 1;
    }
    std::memset(prop, 0, sizeof *prop);
    std::snprintf(prop->name, sizeof prop->name, "%s", hip_prop.name);
    prop->integrated = hip_prop.integrated;
    std::fprintf(stderr, "CAN_ORIENTATION_DEVICE: name=%s integrated=%d id=%d\n", prop->name,
                 prop->integrated, device);
    return 0;
}
