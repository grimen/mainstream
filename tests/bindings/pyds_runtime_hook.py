# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Pace generated file frames and shorten timers for the add/delete oracle."""

import time

import gi

gi.require_version("Gst", "1.0")
from gi.repository import GLib, Gst  # noqa: E402
from pyds_gst_patch import original, replace  # noqa: E402

original_make = original(Gst.ElementFactory, "make")
original_set_property = original(Gst.Element, "set_property")


def make(factory, name=None):
    if factory == "nveglglessink" and name == "nvvideo-renderer":
        element = original_make("fakesink", name)
        element.set_property("sync", False)
        return element
    element = original_make(factory, name)
    if element and factory == "nvinfer" and name == "primary-inference":
        pad = element.get_static_pad("src")

        def pace(_pad, _info, _data):
            time.sleep(0.03)
            return Gst.PadProbeReturn.OK

        pad.add_probe(Gst.PadProbeType.BUFFER, pace, None)
    return element


def timeout_add_seconds(_seconds, callback, *args):
    return GLib.timeout_add(75, callback, *args)


def set_property(element, name, value):
    factory = element.get_factory()
    if (
        name in ("gpu_id", "gpu-id")
        and element.get_name() == "nvvideo-renderer"
        and factory is not None
        and factory.get_name() == "fakesink"
    ):
        return None  # the headless test sink has no CUDA GPU selector
    return original_set_property(element, name, value)


replace(Gst.ElementFactory, "make", make, static=True)
replace(Gst.Element, "set_property", set_property)
GLib.timeout_add_seconds = timeout_add_seconds
