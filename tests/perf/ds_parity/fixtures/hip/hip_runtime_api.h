/* SPDX-License-Identifier: Apache-2.0 */
/* CPU orchestration fixture; this is not GPU execution evidence. */
#ifndef PARITY_FIXTURE_HIP_H
#define PARITY_FIXTURE_HIP_H
#include <stddef.h>
typedef int hipError_t;
enum { hipSuccess = 0, hipMemcpyHostToDevice = 1, hipMemcpyDeviceToHost = 2 };
hipError_t hipMalloc(void **ptr, size_t bytes);
hipError_t hipMemset(void *ptr, int value, size_t bytes);
hipError_t hipFree(void *ptr);
hipError_t hipMemcpy(void *dst, const void *src, size_t bytes, int kind);
#endif
