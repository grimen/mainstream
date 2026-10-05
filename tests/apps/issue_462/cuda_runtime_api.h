/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 * Declaration-only CUDA runtime stand-in for the unmodified parallel-infer app.
 * The app queries integrated-vs-discrete before the pipeline exists. Inference
 * stays inside nvinfer / nvinferserver.
 */
#ifndef ISSUE462_CUDA_RUNTIME_API_H
#define ISSUE462_CUDA_RUNTIME_API_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef int cudaError_t;
struct CUstream_st;
typedef struct CUstream_st *cudaStream_t;
enum { cudaMemcpyHostToHost = 0, cudaMemcpyHostToDevice = 1, cudaMemcpyDeviceToHost = 2,
       cudaMemcpyDeviceToDevice = 3, cudaSuccess = 0 };
struct cudaDeviceProp {
    char name[256];
    int integrated;
};
cudaError_t cudaGetDevice(int *device);
cudaError_t cudaGetDeviceProperties(struct cudaDeviceProp *prop, int device);
cudaError_t cudaMalloc(void **devPtr, size_t size);
cudaError_t cudaFree(void *devPtr);
cudaError_t cudaDeviceSynchronize(void);
cudaError_t cudaMemcpy(void *dst, const void *src, size_t n, int kind);
#ifdef __cplusplus
}
#endif
#endif
