/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
#pragma once
#include <stddef.h>

typedef int cudaError_t;
typedef struct CUstream_st *cudaStream_t;

enum {
    cudaSuccess = 0,
    cudaErrorMemoryAllocation = 2,
    cudaStreamDefault = 0,
    cudaStreamNonBlocking = 1
};

enum cudaMemcpyKind {
    cudaMemcpyHostToHost = 0,
    cudaMemcpyHostToDevice = 1,
    cudaMemcpyDeviceToHost = 2,
    cudaMemcpyDeviceToDevice = 3,
    cudaMemcpyDefault = 4
};

struct float2 {
    float x;
    float y;
};

static inline const char *cudaGetErrorName(cudaError_t err)
{
    return err == cudaSuccess ? "cudaSuccess" : "cudaError";
}

static inline cudaError_t cudaSetDevice(int device)
{
    (void)device;
    return cudaSuccess;
}

static inline cudaError_t cudaMalloc(void **ptr, size_t bytes)
{
    (void)bytes;
    if (ptr)
        *ptr = 0;
    return cudaErrorMemoryAllocation;
}

static inline cudaError_t cudaFree(void *ptr)
{
    (void)ptr;
    return cudaSuccess;
}

static inline cudaError_t cudaMemcpy(void *dst, const void *src, size_t bytes, enum cudaMemcpyKind kind)
{
    (void)dst;
    (void)src;
    (void)bytes;
    (void)kind;
    return cudaErrorMemoryAllocation;
}

static inline cudaError_t cudaGetLastError(void)
{
    return cudaSuccess;
}

/* Success stubs. The acceptance loader uses mem_type cpu and does not call these. */
static inline cudaError_t cudaStreamCreateWithPriority(cudaStream_t *stream, unsigned int flags, int priority)
{
    (void)flags;
    (void)priority;
    if (stream)
        *stream = nullptr;
    return cudaSuccess;
}

static inline cudaError_t cudaStreamDestroy(cudaStream_t stream)
{
    (void)stream;
    return cudaSuccess;
}

static inline cudaError_t cudaStreamSynchronize(cudaStream_t stream)
{
    (void)stream;
    return cudaSuccess;
}
