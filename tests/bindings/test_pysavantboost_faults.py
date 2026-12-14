# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Fault and edge-case tests for src/bindings/pysavantboost/pysavantboost.cpp."""

import ctypes
import os
import sys
import types
import unittest

import numpy as np
import pyds
import pysavantboost


class _FakeAlloc:
    def __init__(self, nbytes: int):
        self._buf = ctypes.create_string_buffer(max(1, int(nbytes)))
        self.ptr = ctypes.addressof(self._buf)


def _install_fake_cupy(mem_type: int):
    cupy = types.ModuleType("cupy")
    cuda = types.ModuleType("cupy.cuda")
    runtime = types.ModuleType("cupy.cuda.runtime")
    runtime.memoryTypeDevice = 2
    runtime.memoryTypeHost = 1
    runtime.memcpyHostToDevice = 1
    runtime.memcpyDeviceToHost = 2

    class _Attrs:
        def __init__(self, t):
            self.type = t

    runtime.pointerGetAttributes = lambda addr: _Attrs(mem_type)
    runtime.memcpy = lambda dst, src, sz, kind: ctypes.memmove(dst, src, sz)
    cuda.runtime = runtime
    cuda.alloc = lambda nbytes: _FakeAlloc(nbytes)
    cupy.cuda = cuda

    saved = {k: sys.modules.get(k) for k in ("cupy", "cupy.cuda", "cupy.cuda.runtime")}
    sys.modules["cupy"] = cupy
    sys.modules["cupy.cuda"] = cuda
    sys.modules["cupy.cuda.runtime"] = runtime
    return saved


def _restore_modules(saved):
    for k, v in saved.items():
        if v is None:
            sys.modules.pop(k, None)
        else:
            sys.modules[k] = v


class PySavantBoostFaults(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        lib_path = os.environ["PYSAVANTBOOST_FAULT_FIXTURE"]
        cls.fx = ctypes.CDLL(lib_path)
        cls.fx.sb_make_surface_buffer.argtypes = [ctypes.c_int, ctypes.c_int]
        cls.fx.sb_make_surface_buffer.restype = ctypes.c_void_p
        cls.fx.sb_unref_buffer.argtypes = [ctypes.c_void_p]
        cls.fx.sb_unref_buffer.restype = None

    def test_cuda_memory_fallbacks_and_host_staging(self):
        # 1. Bare buffer (no qdata, wrong size) -> RuntimeError
        bare = pyds._test_gst_buffer_with_batch(1)
        try:
            with self.assertRaises(RuntimeError):
                pysavantboost.PyDSCudaMemory(bare, 0)
        finally:
            pyds._test_gst_buffer_unref(bare)

        # 2. Buffer with NvBufSurface in buffer memory (no qdata) + invalid batch_id
        buf = self.fx.sb_make_surface_buffer(0, 0)
        try:
            with self.assertRaises(ValueError):
                pysavantboost.PyDSCudaMemory(buf, 5)
            mem = pysavantboost.PyDSCudaMemory(buf, 0)
            self.assertEqual(mem.width, 4)
            self.assertEqual(mem.height, 4)
            self.assertEqual(mem.size, 64)
            self.assertEqual(mem.pitch, 16)

            # Host staging + cached GetMapCudaPtr + UnMapCudaPtr
            saved = _install_fake_cupy(mem_type=1)
            try:
                p1 = mem.GetMapCudaPtr()
                p2 = mem.GetMapCudaPtr()
                self.assertEqual(p1, p2)
                mem.UnMapCudaPtr()
            finally:
                _restore_modules(saved)

            # Device pointer path
            saved = _install_fake_cupy(mem_type=2)
            try:
                p_dev = mem.GetMapCudaPtr()
                self.assertGreater(p_dev, 0)
                mem.UnMapCudaPtr()
            finally:
                _restore_modules(saved)
        finally:
            self.fx.sb_unref_buffer(buf)

        # 3. Pointer fallbacks: mode 1 (cudaBuffer->dataPtr), 2 (mappedAddr.cudaPtr), 3 (addr[0])
        for mode in (1, 2, 3):
            b = self.fx.sb_make_surface_buffer(mode, 1)
            try:
                mem = pysavantboost.PyDSCudaMemory(b, 0)
                saved = _install_fake_cupy(mem_type=2)
                try:
                    self.assertGreater(mem.GetMapCudaPtr(), 0)
                    mem.UnMapCudaPtr()
                finally:
                    _restore_modules(saved)
            finally:
                self.fx.sb_unref_buffer(b)

        # 4. Mode 4: all pointers NULL -> RuntimeError
        b_null = self.fx.sb_make_surface_buffer(4, 1)
        try:
            mem = pysavantboost.PyDSCudaMemory(b_null, 0)
            with self.assertRaises(RuntimeError):
                mem.GetMapCudaPtr()
        finally:
            self.fx.sb_unref_buffer(b_null)

    def test_nms_and_rbbox_edge_cases(self):
        with self.assertRaises(ValueError):
            pysavantboost.nms(np.zeros((2, 5), dtype=np.float32), 0.5, 0.1, 10)

        # Normal crossing rotated boxes + tiny overlapping boxes (|denominator| < 1e-8)
        boxes = np.array(
            [
                [50.0, 50.0, 40.0, 40.0, 25.0, 0.95],
                [55.0, 50.0, 40.0, 40.0, 0.0, 0.85],
                [0.0, 0.0, 1e-5, 1e-5, 0.0, 0.75],
                [0.5e-5, 0.5e-5, 1e-5, 1e-5, 0.0, 0.65],
            ],
            dtype=np.float32,
        )
        res = pysavantboost.nms(boxes, 0.5, 0.1, 10)
        self.assertGreaterEqual(res.shape[0], 1)
        res_topk = pysavantboost.nms(boxes, 0.5, 0.1, 1)
        self.assertEqual(res_topk.shape[0], 1)

        # add_rbbox_to_object_meta & get_rbbox missing/present + null pointer checks for both Meta types
        buf = pyds._test_gst_buffer_with_batch(1)
        try:
            batch = pyds.gst_buffer_get_nvds_batch_meta(buf)
            obj = pyds.nvds_acquire_obj_meta_from_pool(batch)
            orig_get_ptr = pyds.get_ptr
            try:
                pyds.get_ptr = lambda o: 0 if o is None else orig_get_ptr(o)
                with self.assertRaises(ValueError):
                    pysavantboost.get_rbbox(None)
                with self.assertRaises(ValueError):
                    pysavantboost.add_rbbox_to_object_meta(None, obj, pysavantboost.NvRBboxCoords())
            finally:
                pyds.get_ptr = orig_get_ptr
            with self.assertRaises(RuntimeError):
                pysavantboost.get_rbbox(obj)
            coords = pysavantboost.NvRBboxCoords()
            coords.x_center = 10.0
            coords.y_center = 20.0
            coords.width = 5.0
            coords.height = 6.0
            coords.angle = 15.0
            pysavantboost.add_rbbox_to_object_meta(batch, obj, coords)
            got = pysavantboost.get_rbbox(obj)
            self.assertAlmostEqual(got.x_center, 10.0)
        finally:
            pyds._test_gst_buffer_unref(buf)


if __name__ == "__main__":
    unittest.main()
