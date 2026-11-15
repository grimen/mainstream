#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Service Maker Buffer.extract must provide a real DLPack tensor view."""

import ctypes
import gc
import os
import subprocess
import sys
import weakref
from pathlib import Path

import gi

gi.require_version("Gst", "1.0")
import pyds_lite  # noqa: E402
import torch  # noqa: E402
from gi.repository import Gst  # noqa: E402
from pyservicemaker import Buffer  # noqa: E402


def check_host_only_without_gi():
    root = Path(__file__).resolve().parents[3]
    env = {"PATH": os.environ["PATH"], "PYTHONPATH": str(root / "src/bindings")}
    subprocess.run(
        [
            sys.executable,
            "-S",
            "-c",
            "from pyservicemaker import Buffer; "
            "assert not Buffer(); "
            "assert Buffer(4).data == b'\\0' * 4; "
            "assert Buffer(b'data').data == b'data'",
        ],
        env=env,
        check=True,
    )


def main():
    check_host_only_without_gi()
    Gst.init(None)
    gst_buffer = pyds_lite._test_gst_buffer_with_surface(4, 2)
    assert gst_buffer
    try:
        assert Buffer(4).data == b"\0" * 4
        tensor = torch.utils.dlpack.from_dlpack(Buffer(ctypes.c_void_p(gst_buffer)).extract(0))
        assert tuple(tensor.shape) == (2, 4, 4), tensor.shape
        assert tensor.dtype == torch.uint8, tensor.dtype
        assert tensor.device.type == "cpu", tensor.device
        assert torch.numel(tensor) == 32

        gi_buffer = Gst.Buffer.new_allocate(None, 4, None)
        gi_owner = Buffer(gi_buffer)
        assert gi_owner._gst_buffer is gi_buffer
        assert gi_owner.data == b""
        del gi_owner, gi_buffer

        raw_buffer = pyds_lite._test_gst_buffer_with_raw_surface(4, 2)
        assert raw_buffer
        try:
            raw_owner = Buffer(ctypes.c_void_p(raw_buffer))
            owner_ref = weakref.ref(raw_owner)
            raw_view = raw_owner.extract(0)
            capsule = raw_view.__dlpack__()
            del capsule, raw_view, raw_owner
            gc.collect()
            assert owner_ref() is None, "unconsumed capsule retained its Buffer owner"

            raw_owner = Buffer(ctypes.c_void_p(raw_buffer))
            owner_ref = weakref.ref(raw_owner)
            raw_tensor = torch.utils.dlpack.from_dlpack(raw_owner.extract(0))
            assert tuple(raw_tensor.shape) == (2, 4, 4), raw_tensor.shape
            assert raw_tensor.dtype == torch.uint8
            assert raw_tensor.device.type == "cpu"
            raw_tensor.fill_(7)
            pyds_lite._test_gst_buffer_unref(raw_buffer)
            raw_buffer = None
            gc.collect()
            assert int(raw_tensor.sum().item()) == 32 * 7
            del raw_owner
            gc.collect()
            assert owner_ref() is not None, "tensor did not retain its Buffer owner"
            del raw_tensor
            gc.collect()
            assert owner_ref() is None, "tensor did not release its Buffer owner"
        finally:
            if raw_buffer is not None:
                pyds_lite._test_gst_buffer_unref(raw_buffer)
        print("VLLM_BUFFER_DLPACK")
    finally:
        pyds_lite._test_gst_buffer_unref(gst_buffer)


if __name__ == "__main__":
    main()
