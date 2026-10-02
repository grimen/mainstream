/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Force-included before the unmodified sequence sources. GLib and libstdc++
 * are complete before HIP can redefine __noinline__. CUstream_st is the HIP
 * stream tag so nvbufsurftransform.h's cudaStream_t matches hipStream_t. */
#pragma once
#include <string>
#include <unordered_map>
#include <vector>
#include <glib.h>
#ifndef CUstream_st
#define CUstream_st ihipStream_t
#endif
