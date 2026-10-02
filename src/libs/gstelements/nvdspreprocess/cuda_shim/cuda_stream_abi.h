/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Force-include before frozen nvbufsurftransform.h so its cudaStream_t
 * typedef is the same type as hipStream_t. */
#pragma once
#include <hip/hip_runtime_api.h>
#ifndef CUstream_st
#define CUstream_st ihipStream_t
#endif
