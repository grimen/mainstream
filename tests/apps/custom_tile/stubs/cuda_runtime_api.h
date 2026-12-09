/*
 * SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 */
#ifndef CUSTOM_TILE_CUDA_RUNTIME_API_H
#define CUSTOM_TILE_CUDA_RUNTIME_API_H

typedef int cudaError_t;
enum { cudaSuccess = 0 };

struct cudaDeviceProp {
    int integrated;
};

cudaError_t cudaGetDevice(int *device);
cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *properties, int device);

#endif
