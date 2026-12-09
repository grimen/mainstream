/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef FLOW_ANOMALY_CUDA_RUNTIME_API_H
#define FLOW_ANOMALY_CUDA_RUNTIME_API_H

/* The unmodified anomaly app calls cudaGetDevice and cudaGetDeviceProperties
 * and reads cudaDeviceProp.integrated. Anything else fails at compile time. */
typedef enum { cudaSuccess = 0, cudaErrorInvalidValue = 1, cudaErrorUnknown = 999 } cudaError_t;

struct cudaDeviceProp {
    char name[256];
    int integrated;
};

cudaError_t cudaGetDevice(int *device);
cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device);

#endif
