/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Queries the visible HIP device. HIP_VISIBLE_DEVICES=0 on the app child
 * makes that device the RX 7900 XT. integrated is the HIP property, not a
 * hardcoded discrete flag. */
#define __HIP_PLATFORM_AMD__ 1
#include <hip/hip_runtime_api.h>

#include "cuda_runtime_api.h"

#include <stdio.h>
#include <string.h>

static unsigned pci_config_device(const hipDeviceProp_t *hip_prop)
{
    char path[96];
    FILE *file;
    unsigned id = 0;

    /* hip pciDeviceID is the slot, not the PCI configuration device id. */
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

static cudaError_t failed(hipError_t error)
{
    if (error == hipSuccess)
        return cudaSuccess;
    fprintf(stderr, "APP_TEST5_MAINS_HIP_FAIL: %s\n", hipGetErrorString(error));
    return cudaErrorUnknown;
}

cudaError_t cudaGetDevice(int *device)
{
    if (!device)
        return cudaErrorInvalidValue;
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
            "APP_TEST5_MAINS_HIP name=%s arch=%s pciDeviceID=%#x integrated=%d device=%d\n",
            prop->name, hip_prop.gcnArchName, pci_config_device(&hip_prop), prop->integrated,
            device);
    fflush(stderr);
    return cudaSuccess;
}

cudaError_t cudaMemcpy(void *dst, const void *src, size_t count, cudaMemcpyKind kind)
{
    hipMemcpyKind hip_kind;

    if (!dst || !src)
        return cudaErrorInvalidValue;
    switch (kind) {
    case cudaMemcpyHostToHost:
        memcpy(dst, src, count);
        return cudaSuccess;
    case cudaMemcpyHostToDevice:
        hip_kind = hipMemcpyHostToDevice;
        break;
    case cudaMemcpyDeviceToHost:
        hip_kind = hipMemcpyDeviceToHost;
        break;
    case cudaMemcpyDeviceToDevice:
        hip_kind = hipMemcpyDeviceToDevice;
        break;
    default:
        hip_kind = hipMemcpyDefault;
        break;
    }
    return failed(hipMemcpy(dst, src, count, hip_kind));
}
