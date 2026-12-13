# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Match the pinned probe assumptions at its sample-specific pad boundary."""

import ctypes
import os
import pathlib

import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst  # noqa: E402
from pyds_gst_patch import original, replace  # noqa: E402

if os.environ["MAINSTREAM_PYDS_PROBE_META"] == "opticalflow":
    from gi.repository import GLib  # noqa: E402

mode = os.environ["MAINSTREAM_PYDS_PROBE_META"]
fixture = ctypes.CDLL(os.environ["PYDS_SUITE_FIXTURE"])
function_name = {
    "opticalflow": "pyds_suite_restore_flow_meta",
    "preprocess": "pyds_suite_link_preprocess_frames",
    "imagedata": "pyds_suite_attach_image_object",
}[mode]
prepare = getattr(fixture, function_name)
prepare.argtypes = [ctypes.c_void_p]
prepare.restype = ctypes.c_uint
if mode == "opticalflow":
    capture_flow = fixture.pyds_suite_capture_flow_meta
    capture_flow.argtypes = [ctypes.c_void_p]
    capture_flow.restype = ctypes.c_uint
original_make = original(Gst.ElementFactory, "make")
original_set_property = original(Gst.Element, "set_property")
flow_meta_seen = 0
flow_pipeline = None


def flow_image_ready():
    folder = pathlib.Path(os.environ["MAINSTREAM_PYDS_FLOW_DIR"])
    return flow_meta_seen > 0 and any(
        image.stat().st_size > 2 and image.read_bytes()[:2] == b"\xff\xd8"
        for image in folder.rglob("*.jpg")
    )


def end_flow_after_image():
    if flow_pipeline is None or not flow_image_ready():
        return True
    queue = flow_pipeline.get_by_name("q_after_ofvisual")
    source = queue.get_static_pad("src") if queue else None
    if source and source.push_event(Gst.Event.new_eos()):
        print("MAINSTREAM_FLOW_EOS_AFTER_IMAGE", flush=True)
        return False
    return True


if mode == "opticalflow":
    original_pipeline_set_state = original(Gst.Pipeline, "set_state")

    def pipeline_set_state(pipeline, state):
        global flow_pipeline
        result = original_pipeline_set_state(pipeline, state)
        if state == Gst.State.PLAYING:
            flow_pipeline = pipeline
        return result

    replace(Gst.Pipeline, "set_state", pipeline_set_state)
    GLib.timeout_add(100, end_flow_after_image)


def make(factory, name=None):
    if mode == "imagedata" and factory == "nveglglessink" and name == "nvvideo-renderer":
        return original_make("fakesink", name)
    if mode == "preprocess" and factory == "nvv4l2h264enc" and name == "encoder":
        element = original_make("x264enc", name)
        element.set_property("tune", "zerolatency")
        return element
    element = original_make(factory, name)
    target = {
        "opticalflow": ("queue", "q_after_ofvisual"),
        "preprocess": ("nvinfer", "primary-inference"),
        "imagedata": ("nvinfer", "primary-inference"),
    }[mode]
    if mode == "opticalflow" and element and (factory, name) == ("nvof", "nvopticalflow"):
        source = element.get_static_pad("src")

        def capture(_pad, info, _data):
            buffer = info.get_buffer()
            if buffer:
                capture_flow(hash(buffer))
            return Gst.PadProbeReturn.OK

        source.add_probe(Gst.PadProbeType.BUFFER, capture, None)
    if element and (factory, name) == target:
        pad = element.get_static_pad("src")

        def adapt(_pad, info, _data):
            global flow_meta_seen
            buffer = info.get_buffer()
            if buffer:
                found = prepare(hash(buffer))
                if mode == "opticalflow" and found:
                    flow_meta_seen += found
            return Gst.PadProbeReturn.OK

        pad.add_probe(Gst.PadProbeType.BUFFER, adapt, None)
    return element


def set_property(element, name, value):
    factory = element.get_factory()
    factory_name = factory.get_name() if factory else None
    if mode == "preprocess" and element.get_name() == "encoder" and factory_name == "x264enc":
        if name == "bitrate" and value == 4000000:
            value = 4000  # NVIDIA uses bit/s; x264enc uses kbit/s
        elif name == "insert-sps-pps":
            return None  # x264enc emits sequence headers by default
    if mode == "preprocess" and name == "caps" and factory_name == "capsfilter":
        expected = Gst.Caps.from_string("video/x-raw(memory:NVMM),format=I420")
        if element.get_name() == "filter" and value.is_equal(expected):
            value = Gst.Caps.from_string("video/x-raw,format=I420")
    return original_set_property(element, name, value)


replace(Gst.ElementFactory, "make", make, static=True)
replace(Gst.Element, "set_property", set_property)
