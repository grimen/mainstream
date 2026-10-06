# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Load the HIP query used by the stock platform_info import."""

from __future__ import annotations

import ctypes
from pathlib import Path

_LIB = None


def library():
    global _LIB
    if _LIB is None:
        path = Path(__file__).resolve().parents[1] / "_shim" / "libms_hip_device.so"
        if not path.is_file():
            raise OSError(f"HIP device library missing: {path}")
        _LIB = ctypes.CDLL(str(path))
        _LIB.ms_hip_init.restype = ctypes.c_int
        _LIB.ms_hip_device_count.argtypes = [ctypes.POINTER(ctypes.c_int)]
        _LIB.ms_hip_device_count.restype = ctypes.c_int
        _LIB.ms_hip_device_props.argtypes = [ctypes.c_int, ctypes.POINTER(ctypes.c_int)]
        _LIB.ms_hip_device_props.restype = ctypes.c_int
    return _LIB
