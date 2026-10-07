# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""CuPy surface used by deepstream-imagedata-multistream-cupy.

cupy-rocm-7-0 14.2.0 imports on this ROCm 7.2 box, but hiprtc cannot compile
the sample's channel update against GCC 16 libstdc++. This module is the
write that sample performs: wrap a HIP pointer and apply

    frame[:, :, 0] = 0.5 * frame[:, :, 0] + 0.5

The bytes move with hipMemcpy. CUPY_HIP_WRITE is the evidence the pointer
was read and stored.
"""

from __future__ import annotations

import ctypes
import os
from pathlib import Path

import numpy as np

from cupy.cuda.memory import MemoryPointer

_LIB = None
_HTOD = 1
_DTOH = 2


def _hip():
    global _LIB
    if _LIB is not None:
        return _LIB
    root = os.environ.get("ROCM_PATH", "/opt/rocm")
    lib = ctypes.CDLL(str(Path(root) / "lib" / "libamdhip64.so"))
    lib.hipMemcpy.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_int]
    lib.hipMemcpy.restype = ctypes.c_int
    lib.hipDeviceSynchronize.argtypes = []
    lib.hipDeviceSynchronize.restype = ctypes.c_int
    _LIB = lib
    return lib


class _Channel:
    def __init__(self, array, channel):
        self.array = array
        self.channel = channel

    def __mul__(self, scale):
        return _Scaled(self, scale)

    def __rmul__(self, scale):
        return _Scaled(self, scale)


class _Scaled:
    def __init__(self, channel, scale):
        self.channel = channel
        self.scale = scale

    def __add__(self, bias):
        return _Affine(self.channel, self.scale, bias)


class _Affine:
    def __init__(self, channel, scale, bias):
        self.channel = channel
        self.scale = scale
        self.bias = bias


class ndarray:
    """View of an unowned HIP allocation. Only the sample's channel write is implemented."""

    def __init__(self, shape, dtype, memptr, strides, order="C"):
        del dtype, order
        if not isinstance(memptr, MemoryPointer):
            raise TypeError("memptr must be a cupy.cuda.MemoryPointer")
        self.shape = tuple(int(n) for n in shape)
        self.strides = tuple(int(n) for n in strides)
        self.ptr = int(memptr.ptr)
        self.size = int(memptr.mem.size) - int(memptr.offset)
        if self.size < 1 or self.ptr == 0:
            raise ValueError("empty HIP surface")
        last = 0
        for length, stride in zip(self.shape, self.strides):
            if length > 0:
                last += (length - 1) * stride
        if last >= self.size:
            raise ValueError(f"surface span {last + 1} exceeds {self.size} bytes")

    def __getitem__(self, key):
        if (
            isinstance(key, tuple)
            and len(key) == 3
            and key[0] == slice(None)
            and key[1] == slice(None)
            and isinstance(key[2], int)
        ):
            return _Channel(self, key[2])
        raise NotImplementedError(f"cupy slice {key!r} is outside the sample surface")

    def __setitem__(self, key, value):
        if not isinstance(value, _Affine) or value.channel.array is not self:
            raise TypeError("cupy assignment is not the sample channel update")
        if not (
            isinstance(key, tuple)
            and len(key) == 3
            and key[2] == value.channel.channel
        ):
            raise NotImplementedError(f"cupy assign {key!r} is outside the sample surface")
        host = bytearray(self.size)
        buf = (ctypes.c_uint8 * self.size).from_buffer(host)
        hip = _hip()
        err = hip.hipMemcpy(buf, ctypes.c_void_p(self.ptr), self.size, _DTOH)
        if err != 0:
            raise RuntimeError(f"hipMemcpy DtoH failed: {err}")
        view = np.ndarray(self.shape, np.uint8, host, strides=self.strides)
        channel = value.channel.channel
        view[:, :, channel] = value.scale * view[:, :, channel] + value.bias
        err = hip.hipMemcpy(ctypes.c_void_p(self.ptr), buf, self.size, _HTOD)
        if err != 0:
            raise RuntimeError(f"hipMemcpy HtoD failed: {err}")
        print(
            f"CUPY_HIP_WRITE ptr={self.ptr:#x} bytes={self.size} channel={channel}",
            flush=True,
        )


def _sync():
    err = _hip().hipDeviceSynchronize()
    if err != 0:
        raise RuntimeError(f"hipDeviceSynchronize failed: {err}")
