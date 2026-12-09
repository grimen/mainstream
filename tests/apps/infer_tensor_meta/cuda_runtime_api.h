// SPDX-FileCopyrightText: 2026 mainstream contributors
// SPDX-License-Identifier: Apache-2.0
// Compile-only shim. The acceptance runner refuses a binary linked to this stub.
#ifndef INFER_TENSOR_META_CUDA_COMPILE_STUB_H
#define INFER_TENSOR_META_CUDA_COMPILE_STUB_H
#include <stddef.h>
typedef int cudaError_t;
enum { cudaMemcpyDeviceToHost = 2 };
struct cudaDeviceProp {
    char name[256];
    int integrated;
};
extern "C" cudaError_t cudaGetDevice(int *);
extern "C" cudaError_t cudaGetDeviceProperties(cudaDeviceProp *, int);
extern "C" cudaError_t cudaMemcpy(void *, const void *, size_t, int);
#endif
