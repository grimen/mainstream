// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 mainstream contributors
#include "cuda_runtime_api.h"
#include <cstdlib>
extern "C" int cudaGetDevice(int *)
{
    std::abort();
}
extern "C" int cudaGetDeviceProperties(cudaDeviceProp *, int)
{
    std::abort();
}
