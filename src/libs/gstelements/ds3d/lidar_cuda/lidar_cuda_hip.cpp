/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* HIP bodies for the stock lidar file loader. The app child sets
 * HIP_VISIBLE_DEVICES=0 so device 0 is the RX 7900 XT. */
#define __HIP_PLATFORM_AMD__ 1
#include <hip/hip_runtime_api.h>

#include "cuda_runtime_api.h"

#include <stdio.h>

static unsigned pci_config_device(const hipDeviceProp_t *hip_prop)
{
    char path[96];
    FILE *file;
    unsigned id = 0;

    snprintf(path, sizeof path, "/sys/bus/pci/devices/%04x:%02x:%02x.0/device",
             hip_prop->pciDomainID, hip_prop->pciBusID, hip_prop->pciDeviceID);
    file = fopen(path, "r");
    if (!file)
        return 0;
    if (fscanf(file, "0x%x", &id) != 1)
        id = 0;
    fclose(file);
    return id;
}

static void note_device(int device)
{
    static int noted = -1;
    hipDeviceProp_t prop;

    if (noted == device)
        return;
    if (hipGetDeviceProperties(&prop, device) != hipSuccess)
        return;
    noted = device;
    fprintf(stderr, "MAINSTREAM_HIP name=%s arch=%s pciDeviceID=%#x integrated=%d device=%d\n",
            prop.name, prop.gcnArchName, pci_config_device(&prop), prop.integrated, device);
    fflush(stderr);
}

const char *cudaGetErrorName(cudaError_t error)
{
    if (error == cudaSuccess)
        return "cudaSuccess";
    if (error == cudaErrorInvalidValue)
        return "cudaErrorInvalidValue";
    if (error == cudaErrorMemoryAllocation)
        return "cudaErrorMemoryAllocation";
    return "cudaErrorUnknown";
}

cudaError_t cudaSetDevice(int device)
{
    (void)hipInit(0);
    if (hipSetDevice(device) != hipSuccess)
        return cudaErrorUnknown;
    note_device(device);
    return cudaSuccess;
}

cudaError_t cudaMalloc(void **ptr, size_t bytes)
{
    if (!ptr)
        return cudaErrorInvalidValue;
    (void)hipInit(0);
    if (hipMalloc(ptr, bytes ? bytes : 1) != hipSuccess)
        return cudaErrorMemoryAllocation;
    return cudaSuccess;
}

cudaError_t cudaFree(void *ptr)
{
    if (!ptr)
        return cudaSuccess;
    if (hipFree(ptr) != hipSuccess)
        return cudaErrorUnknown;
    return cudaSuccess;
}

cudaError_t cudaMemcpy(void *dst, const void *src, size_t bytes, cudaMemcpyKind kind)
{
    hipMemcpyKind hip_kind = hipMemcpyHostToHost;

    if (!bytes)
        return cudaSuccess;
    if (kind == cudaMemcpyHostToDevice)
        hip_kind = hipMemcpyHostToDevice;
    else if (kind == cudaMemcpyDeviceToHost)
        hip_kind = hipMemcpyDeviceToHost;
    else if (kind == cudaMemcpyDeviceToDevice)
        hip_kind = hipMemcpyDeviceToDevice;
    (void)hipInit(0);
    if (hipMemcpy(dst, src, bytes, hip_kind) != hipSuccess)
        return cudaErrorUnknown;
    return cudaSuccess;
}

cudaError_t cudaStreamCreateWithPriority(cudaStream_t *stream, unsigned int flags, int priority)
{
    hipStream_t hip_stream = nullptr;

    (void)hipInit(0);
    if (hipStreamCreateWithPriority(&hip_stream, flags, priority) != hipSuccess)
        return cudaErrorUnknown;
    if (stream)
        *stream = reinterpret_cast<cudaStream_t>(hip_stream);
    return cudaSuccess;
}

cudaError_t cudaStreamDestroy(cudaStream_t stream)
{
    if (!stream)
        return cudaSuccess;
    if (hipStreamDestroy(reinterpret_cast<hipStream_t>(stream)) != hipSuccess)
        return cudaErrorUnknown;
    return cudaSuccess;
}

cudaError_t cudaStreamSynchronize(cudaStream_t stream)
{
    if (hipStreamSynchronize(reinterpret_cast<hipStream_t>(stream)) != hipSuccess)
        return cudaErrorUnknown;
    return cudaSuccess;
}
