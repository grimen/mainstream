/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/*
 * libnvds_mem_allocator — NvDsMemoryAllocator over malloc and HIP.
 * Contract: includes/NvDsMemoryAllocator.h (frozen).
 */
#include "NvDsMemoryAllocator.h"

#include <cstdlib>

#ifdef MAINSTREAM_HAVE_HIP
#include <hip/hip_runtime_api.h>
#endif

static NvDsMemType resolve_type(NvDsMemType t)
{
    if (t != NVDS_MEM_DEFAULT)
        return t;
#ifdef MAINSTREAM_HAVE_HIP
    int devices = 0;
    if (hipGetDeviceCount(&devices) == hipSuccess && devices > 0)
        return NVDS_MEM_CUDA_DEVICE;
    return NVDS_MEM_SYSTEM;
#else
    return NVDS_MEM_SYSTEM;
#endif
}

NvDsMemoryAllocator::NvDsMemoryAllocator(uint32_t gpuId, NvDsMemType memType)
    : gpuId(gpuId), memType(memType)
{
}

void *NvDsMemoryAllocator::Allocate(uint32_t size)
{
    if (size == 0)
        return nullptr;
    NvDsMemType t = resolve_type(memType);
    if (t == NVDS_MEM_SYSTEM)
        return std::malloc(size);
#ifdef MAINSTREAM_HAVE_HIP
    if (hipSetDevice(static_cast<int>(gpuId)) != hipSuccess)
        return nullptr;
    void *p = nullptr;
    hipError_t e = hipErrorUnknown;
    if (t == NVDS_MEM_CUDA_DEVICE)
        e = hipMalloc(&p, size);
    else if (t == NVDS_MEM_CUDA_PINNED)
        e = hipHostMalloc(&p, size, hipHostMallocDefault);
    else if (t == NVDS_MEM_CUDA_UNIFIED)
        e = hipMallocManaged(&p, size);
    else
        return nullptr;
    if (e != hipSuccess)
        return nullptr;
    return p;
#else
    (void)gpuId;
    return nullptr;
#endif
}

void NvDsMemoryAllocator::Deallocate(void *data)
{
    if (!data)
        return;
    NvDsMemType t = resolve_type(memType);
    if (t == NVDS_MEM_SYSTEM) {
        std::free(data);
        return;
    }
#ifdef MAINSTREAM_HAVE_HIP
    (void)hipSetDevice(static_cast<int>(gpuId));
    if (t == NVDS_MEM_CUDA_PINNED)
        (void)hipHostFree(data);
    else
        (void)hipFree(data);
#else
    std::free(data);
#endif
}
