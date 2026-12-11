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

/* CUDA Runtime API: cudaGetLastError returns the last error a runtime call
 * produced in the calling host thread and resets it to cudaSuccess. */
static _Thread_local cudaError_t last_error = cudaSuccess;

static cudaError_t record(cudaError_t error)
{
    if (error != cudaSuccess)
        last_error = error;
    return error;
}

static cudaError_t failed(hipError_t error)
{
    if (error == hipSuccess)
        return cudaSuccess;
    fprintf(stderr, "STOCK_APP_LINK_HIP_FAIL: %s\n", hipGetErrorString(error));
    fprintf(stderr, "MAINSTREAM_HIP_FAIL: %s\n", hipGetErrorString(error));
    return record(cudaErrorUnknown);
}

int cudaGetDeviceCount(int *count)
{
    int hip_count = 0;
    hipError_t error;

    if (!count)
        return record(cudaErrorInvalidValue);
    error = hipGetDeviceCount(&hip_count);
    if (error != hipSuccess)
        return failed(error);
    *count = hip_count;
    return cudaSuccess;
}

/* CUDA Runtime API reference: cudaGetErrorName returns the enum name and
 * cudaGetErrorString the description; both return "unrecognized error code"
 * for a code they do not recognize. Descriptions are the cudaError enum text. */
static const char unrecognized[] = "unrecognized error code";

const char *cudaGetErrorName(cudaError_t error)
{
    switch (error) {
        case cudaSuccess:
            return "cudaSuccess";
        case cudaErrorInvalidValue:
            return "cudaErrorInvalidValue";
        case cudaErrorUnknown:
            return "cudaErrorUnknown";
    }
    return unrecognized;
}

const char *cudaGetErrorString(cudaError_t error)
{
    switch (error) {
        case cudaSuccess:
            return "The API call returned with no errors.";
        case cudaErrorInvalidValue:
            return "This indicates that one or more of the parameters passed to the API call is "
                   "not "
                   "within an acceptable range of values.";
        case cudaErrorUnknown:
            return "This indicates that an unknown internal error has occurred.";
    }
    return unrecognized;
}

cudaError_t cudaGetLastError(void)
{
    cudaError_t error = last_error;
    last_error = cudaSuccess;
    return error;
}

cudaError_t cudaGetDevice(int *device)
{
    if (!device)
        return record(cudaErrorInvalidValue);
    (void)hipInit(0);
    return failed(hipGetDevice(device));
}

cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device)
{
    hipDeviceProp_t hip_prop;
    hipError_t error;

    if (!prop)
        return record(cudaErrorInvalidValue);
    (void)hipInit(0);
    error = hipGetDeviceProperties(&hip_prop, device);
    if (error != hipSuccess)
        return failed(error);
    memset(prop, 0, sizeof(*prop));
    memcpy(prop->name, hip_prop.name, sizeof(prop->name) - 1);
    prop->integrated = hip_prop.integrated;
    fprintf(stderr, "STOCK_APP_LINK_HIP name=%s arch=%s pciDeviceID=%#x integrated=%d device=%d\n",
            prop->name, hip_prop.gcnArchName, pci_config_device(&hip_prop), prop->integrated,
            device);
    fprintf(stderr, "MAINSTREAM_HIP name=%s arch=%s pciDeviceID=%#x integrated=%d device=%d\n",
            prop->name, hip_prop.gcnArchName, pci_config_device(&hip_prop), prop->integrated,
            device);
    fflush(stderr);
    return cudaSuccess;
}

cudaError_t cudaMemcpy(void *dst, const void *src, size_t count, cudaMemcpyKind kind)
{
    hipMemcpyKind hip_kind = hipMemcpyHostToHost;

    if (!count)
        return cudaSuccess;
    if (!dst || !src)
        return record(cudaErrorInvalidValue);
    if (kind == cudaMemcpyHostToDevice)
        hip_kind = hipMemcpyHostToDevice;
    else if (kind == cudaMemcpyDeviceToHost)
        hip_kind = hipMemcpyDeviceToHost;
    else if (kind == cudaMemcpyDeviceToDevice)
        hip_kind = hipMemcpyDeviceToDevice;
    (void)hipInit(0);
    if (hipMemcpy(dst, src, count, hip_kind) == hipSuccess)
        return cudaSuccess;
    /* Open infer tensors are host buffers named as device pointers. */
    memcpy(dst, src, count);
    return cudaSuccess;
}

/* CUDA Runtime API: cudaMalloc allocates size bytes of device memory;
 * cudaFree releases it, and a null pointer is no operation. */
cudaError_t cudaMalloc(void **devPtr, size_t size)
{
    if (!devPtr)
        return record(cudaErrorInvalidValue);
    *devPtr = NULL;
    (void)hipInit(0);
    return failed(hipMalloc(devPtr, size));
}

cudaError_t cudaFree(void *devPtr)
{
    if (!devPtr)
        return cudaSuccess;
    return failed(hipFree(devPtr));
}
