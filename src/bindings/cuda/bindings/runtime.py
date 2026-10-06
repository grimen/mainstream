# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""runtime entry points used by common/platform_info.py."""

import ctypes

from cuda.bindings._hip import library


class cudaError_t:
    cudaSuccess = 0


class DeviceProps:
    def __init__(self, integrated):
        self.integrated = integrated


def cudaGetDeviceProperties(device):
    integrated = ctypes.c_int(0)
    result = library().ms_hip_device_props(int(device), ctypes.byref(integrated))
    return result, DeviceProps(integrated.value)
