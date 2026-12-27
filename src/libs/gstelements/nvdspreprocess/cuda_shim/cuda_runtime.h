/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Host CUDA runtime names mapped onto HIP. Kernel translation units see the
 * HIP launch API; g++ translation units see the host API only. */
#pragma once
#include <stddef.h>
/* Without ROCm there is nothing to map: the frozen header's own cudaStream_t is
 * enough for the host sources that include this. */
#if __has_include(<hip/hip_runtime_api.h>)
#if defined(__HIPCC__)
#include <hip/hip_runtime.h>
#else
#include <hip/hip_runtime_api.h>
#endif
#ifndef CUstream_st
#define CUstream_st ihipStream_t
#endif
typedef hipError_t cudaError_t;
typedef hipStream_t cudaStream_t;
#ifndef cudaSuccess
#define cudaSuccess hipSuccess
#endif
#ifndef cudaMemcpyDeviceToDevice
#define cudaMemcpyDeviceToDevice hipMemcpyDeviceToDevice
#endif

static inline cudaError_t cudaSetDevice(int device)
{
    return hipSetDevice(device);
}
static inline cudaError_t cudaGetLastError(void)
{
    return hipGetLastError();
}
static inline const char *cudaGetErrorName(cudaError_t err)
{
    return hipGetErrorName(err);
}
static inline cudaError_t cudaStreamCreateWithPriority(cudaStream_t *stream, unsigned int flags,
                                                       int priority)
{
    return hipStreamCreateWithPriority(stream, flags, priority);
}
static inline cudaError_t cudaStreamSynchronize(cudaStream_t stream)
{
    return hipStreamSynchronize(stream);
}
static inline cudaError_t cudaStreamDestroy(cudaStream_t stream)
{
    return hipStreamDestroy(stream);
}
static inline cudaError_t cudaMemcpyAsync(void *dst, const void *src, size_t bytes,
                                          hipMemcpyKind kind, cudaStream_t stream)
{
    return hipMemcpyAsync(dst, src, bytes, kind, stream);
}
static inline cudaError_t cudaMalloc(void **ptr, size_t bytes)
{
    return hipMalloc(ptr, bytes);
}
static inline cudaError_t cudaFree(void *ptr)
{
    return hipFree(ptr);
}
#endif
