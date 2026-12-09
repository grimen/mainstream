/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#ifndef IMAGE_DECODE_CUDA_RUNTIME_API_H
#define IMAGE_DECODE_CUDA_RUNTIME_API_H

/* The two CUDA runtime calls in the unmodified image-decode sample. A new
 * call fails at compile time instead of falling through to libcudart. */
typedef enum { cudaSuccess = 0, cudaErrorInvalidValue = 1, cudaErrorUnknown = 999 } cudaError_t;
struct cudaDeviceProp {
    char name[256];
    int integrated;
};

cudaError_t cudaGetDevice(int *device);
cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device);

#endif
