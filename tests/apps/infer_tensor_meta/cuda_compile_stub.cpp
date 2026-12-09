// SPDX-FileCopyrightText: 2026 mainstream contributors
// SPDX-License-Identifier: Apache-2.0
#include "cuda_runtime_api.h"
#include <cstdlib>
extern "C" cudaError_t cudaGetDevice(int *)
{
    std::abort();
}
extern "C" cudaError_t cudaGetDeviceProperties(cudaDeviceProp *, int)
{
    std::abort();
}
extern "C" cudaError_t cudaMemcpy(void *, const void *, size_t, int)
{
    std::abort();
}
