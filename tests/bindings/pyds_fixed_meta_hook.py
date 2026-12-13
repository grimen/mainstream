# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Attach deterministic inference metadata before unchanged app pad probes."""

import ctypes
import os

import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst  # noqa: E402
from pyds_gst_patch import original, replace  # noqa: E402

kind = os.environ["MAINSTREAM_PYDS_FIXED_META"]
factory_name, element_name, fixture_kind = {
    "ssd": ("nvinferserver", "primary-inference", 1),
    "segmentation": ("nvinfer", "primary-nvinference-engine", 2),
}[kind]
fixture = ctypes.CDLL(os.environ["PYDS_SUITE_FIXTURE"])
attach = fixture.pyds_suite_attach_fixed_meta
attach.argtypes = [ctypes.c_void_p, ctypes.c_int]
attach.restype = ctypes.c_uint
original_make = original(Gst.ElementFactory, "make")


def make(factory, name=None):
    element = original_make(factory, name)
    if element and factory == factory_name and name == element_name:
        pad = element.get_static_pad("src")

        def inject(_pad, info, _data):
            buffer = info.get_buffer()
            if buffer:
                attach(hash(buffer), fixture_kind)
            return Gst.PadProbeReturn.OK

        pad.add_probe(Gst.PadProbeType.BUFFER, inject, None)
    return element


replace(Gst.ElementFactory, "make", make, static=True)
