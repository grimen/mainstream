/* SPDX-License-Identifier: Apache-2.0 */
/* SPDX-FileCopyrightText: 2026 mainstream contributors */
/* Host stand-in so the open lidar loader can compile without libcuda.
 * The acceptance config uses mem_type cpu, so these calls are not taken. */
#pragma once
#include "cuda_runtime_api.h"
