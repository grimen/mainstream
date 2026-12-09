/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef APPSRC_CUDA_CUDA_RUNTIME_API_H
#define APPSRC_CUDA_CUDA_RUNTIME_API_H

#include <stddef.h>

/* The five CUDA runtime calls in the unmodified appsrc sample. A new call
 * fails at compile time instead of falling through to libcudart. */
typedef enum { cudaSuccess = 0, cudaErrorInvalidValue = 1, cudaErrorUnknown = 999 } cudaError_t;
typedef enum {
    cudaMemcpyHostToDevice = 1,
    cudaMemcpyDeviceToHost = 2,
    cudaMemcpyDeviceToDevice = 3
} cudaMemcpyKind;
struct cudaDeviceProp {
    char name[256];
    int integrated;
};

cudaError_t cudaGetDevice(int *device);
cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device);
cudaError_t cudaMalloc(void **pointer, size_t bytes);
cudaError_t cudaMemcpy(void *dst, const void *src, size_t bytes, cudaMemcpyKind kind);
cudaError_t cudaFree(void *pointer);

#endif
