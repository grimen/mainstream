/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Host stand-in for the CUDA driver header. Does not define cudaStream_t;
 * nvbufsurftransform.h owns that typedef after CUstream_st is ihipStream_t. */
#pragma once
#include <stddef.h>
