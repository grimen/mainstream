/* SPDX-License-Identifier: Apache-2.0
 * SPDX-FileCopyrightText: 2026 mainstream contributors
 *
 * CPU-only stand-in for CUDA Runtime so the fork nvinfer *parsers* compile
 * in the cpu-ci container. Not a CUDA implementation. Parsers are unmodified.
 *
 * Do not typedef cudaStream_t here — nvbufsurftransform.h owns that typedef
 * and a second identical typedef is ill-formed in C++.
 */
#ifndef __CUDA_RUNTIME_API_H__
#define __CUDA_RUNTIME_API_H__

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { cudaSuccess = 0, cudaErrorInvalidValue = 1, cudaErrorUnknown = 999 } cudaError_t;

int cudaGetDeviceCount(int *count);
const char *cudaGetErrorName(cudaError_t error);
cudaError_t cudaGetLastError(void);

#ifdef __cplusplus
}
#endif

#endif /* __CUDA_RUNTIME_API_H__ */
