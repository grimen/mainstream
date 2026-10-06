# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""driver entry points used by common/platform_info.py."""

import ctypes

from cuda.bindings._hip import library


class CUresult:
    CUDA_SUCCESS = 0


def cuInit(_flags):
    return (library().ms_hip_init(),)


def cuDeviceGetCount():
    count = ctypes.c_int(0)
    result = library().ms_hip_device_count(ctypes.byref(count))
    return result, count.value
