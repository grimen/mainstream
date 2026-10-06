/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* HIP implementation of the CUDA runtime calls the stock apps make.
 * HIP_VISIBLE_DEVICES=0 on the app child selects the RX 7900 XT.
 * integrated is the HIP property, not a hardcoded flag. */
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
    fprintf(stderr, "ISSUE_758_HIP_FAIL: %s\n", hipGetErrorString(error));
    return cudaErrorUnknown;
}

int cudaGetDeviceCount(int *count)
{
    int hip_count = 0;
    hipError_t error;

    if (!count)
        return cudaErrorInvalidValue;
    error = hipGetDeviceCount(&hip_count);
    if (error != hipSuccess)
        return failed(error);
    *count = hip_count;
    return cudaSuccess;
}

const char *cudaGetErrorName(cudaError_t error)
{
    if (error == cudaSuccess)
        return "cudaSuccess";
    if (error == cudaErrorInvalidValue)
        return "cudaErrorInvalidValue";
    return "cudaErrorUnknown";
}

cudaError_t cudaGetLastError(void)
{
    return cudaSuccess;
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
            "ISSUE_758_HIP name=%s arch=%s pciDeviceID=%#x integrated=%d device=%d\n",
            prop->name, hip_prop.gcnArchName, pci_config_device(&hip_prop), prop->integrated,
            device);
    fflush(stderr);
    return cudaSuccess;
}
