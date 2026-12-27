/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Force-include before frozen nvbufsurftransform.h so its cudaStream_t
 * typedef is the same type as hipStream_t. */
#pragma once
/* Without ROCm the frozen header keeps its own opaque stream type; the sequence
 * path then refuses to open (no HIP device). */
#if __has_include(<hip/hip_runtime_api.h>)
#include <hip/hip_runtime_api.h>
#ifndef CUstream_st
#define CUstream_st ihipStream_t
#endif
#endif
