# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Match the pinned probe assumptions at its sample-specific pad boundary."""

import ctypes
import os
import pathlib

import gi

gi.require_version("Gst", "1.0")
from gi.repository import Gst  # noqa: E402

if os.environ["MAINSTREAM_PYDS_PROBE_META"] == "imagedata":
    gi.require_version("GstVideo", "1.0")
    import numpy as np
    import pyds
    from gi.repository import GstVideo  # noqa: E402
elif os.environ["MAINSTREAM_PYDS_PROBE_META"] == "opticalflow":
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
elif mode == "imagedata":
    copy_nv12_frame = fixture.pyds_suite_copy_nv12_frame
    copy_nv12_frame.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint,
        ctypes.c_void_p,
        ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_uint),
        ctypes.POINTER(ctypes.c_uint),
    ]
    copy_nv12_frame.restype = ctypes.c_uint
original_make = Gst.ElementFactory.make
original_set_property = Gst.Element.set_property
original_add_probe = Gst.Pad.add_probe
image_buffers = {}
image_frames = {}
flow_meta_seen = 0
flow_pipeline = None


def rgba_from_buffer(buffer, caps, batch_id):
    """Copy a raw RGBA frame without interpreting pixel bytes as NvBufSurface."""
    info = GstVideo.VideoInfo.new_from_caps(caps)
    if info is None or info.finfo.name != "RGBA":
        raise ValueError("image probe expected raw RGBA caps")
    width, height = int(info.width), int(info.height)
    stride, frame_size = int(info.stride[0]), int(info.size)
    if batch_id < 0 or stride < width * 4 or frame_size < stride * height:
        raise ValueError("invalid RGBA batch index or stride")
    offset = int(batch_id) * frame_size + int(info.offset[0])
    if offset + stride * height > buffer.get_size():
        raise ValueError("RGBA buffer does not contain the requested batch frame")
    ok, mapped = buffer.map(Gst.MapFlags.READ)
    if not ok:
        raise RuntimeError("could not map raw RGBA GstBuffer")
    try:
        return np.ndarray(
            (height, width, 4),
            dtype=np.uint8,
            buffer=mapped.data,
            offset=offset,
            strides=(stride, 4, 1),
        ).copy()
    finally:
        buffer.unmap(mapped)


def get_image_surface(buffer_address, batch_id=0):
    pair = image_buffers.get(int(buffer_address))
    if pair is None:
        raise ValueError("image surface requested outside the active image probe")
    if isinstance(pair, dict):
        frame = pair.get(int(batch_id))
        if frame is None:
            raise ValueError("requested batch frame was not captured from its source surface")
        return frame.copy()
    return rgba_from_buffer(*pair, int(batch_id))


def nv12_to_rgba(pixels, width, height):
    luma = np.maximum(pixels[:height].astype(np.int32) - 16, 0)
    chroma = pixels[height:].reshape(height // 2, width // 2, 2).astype(np.int32)
    u = chroma[:, :, 0].repeat(2, axis=0).repeat(2, axis=1) - 128
    v = chroma[:, :, 1].repeat(2, axis=0).repeat(2, axis=1) - 128
    scaled = 298 * luma + 128
    rgba = np.empty((height, width, 4), dtype=np.uint8)
    rgba[:, :, 0] = np.clip((scaled + 409 * v) >> 8, 0, 255)
    rgba[:, :, 1] = np.clip((scaled - 100 * u - 208 * v) >> 8, 0, 255)
    rgba[:, :, 2] = np.clip((scaled + 516 * u) >> 8, 0, 255)
    rgba[:, :, 3] = 255
    return rgba


def capture_image_frames(buffer):
    batch = pyds.gst_buffer_get_nvds_batch_meta(hash(buffer))
    if batch is None:
        return 0
    count = 0
    frame_node = batch.frame_meta_list
    while frame_node is not None:
        frame = pyds.NvDsFrameMeta.cast(frame_node.data)
        width, height = ctypes.c_uint(), ctypes.c_uint()
        args = (hash(buffer), int(frame.batch_id))
        if copy_nv12_frame(*args, None, 0, ctypes.byref(width), ctypes.byref(height)):
            pixels = np.empty((height.value * 3 // 2, width.value), dtype=np.uint8)
            if copy_nv12_frame(
                *args,
                pixels.ctypes.data,
                pixels.nbytes,
                ctypes.byref(width),
                ctypes.byref(height),
            ):
                image_frames[(int(frame.source_id), int(frame.frame_num))] = nv12_to_rgba(
                    pixels, width.value, height.value
                )
                count += 1
        frame_node = frame_node.next
    return count


def add_probe(pad, probe_type, callback, *args):
    parent = pad.get_parent_element()
    if (
        mode == "imagedata"
        and parent is not None
        and parent.get_name() == "nvtiler"
        and pad.get_name() == "sink"
        and callback.__name__ == "tiler_sink_pad_buffer_probe"
    ):
        upstream_callback = callback

        def safe_image_probe(_pad, info, *callback_args):
            buffer = info.get_buffer()
            if not buffer:
                return upstream_callback(_pad, info, *callback_args)
            key = hash(buffer)
            batch = pyds.gst_buffer_get_nvds_batch_meta(key)
            frames = {}
            frame_node = batch.frame_meta_list if batch else None
            while frame_node is not None:
                frame = pyds.NvDsFrameMeta.cast(frame_node.data)
                captured = image_frames.pop((int(frame.source_id), int(frame.frame_num)), None)
                if captured is not None:
                    frames[int(frame.batch_id)] = captured
                frame_node = frame_node.next
            image_buffers[key] = frames if frames else (buffer, _pad.get_current_caps())
            try:
                return upstream_callback(_pad, info, *callback_args)
            finally:
                image_buffers.pop(key, None)

        callback = safe_image_probe
    return original_add_probe(pad, probe_type, callback, *args)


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


if mode == "imagedata":
    pyds.get_nvds_buf_surface = get_image_surface
    Gst.Pad.add_probe = add_probe
elif mode == "opticalflow":
    original_pipeline_set_state = Gst.Pipeline.set_state

    def pipeline_set_state(pipeline, state):
        global flow_pipeline
        result = original_pipeline_set_state(pipeline, state)
        if state == Gst.State.PLAYING:
            flow_pipeline = pipeline
        return result

    Gst.Pipeline.set_state = pipeline_set_state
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
        if mode == "imagedata":
            sink = element.get_static_pad("sink")

            def capture_image(_pad, info, _data):
                buffer = info.get_buffer()
                if buffer:
                    # The host converter retains batch metadata but flattens its pixels.
                    capture_image_frames(buffer)
                return Gst.PadProbeReturn.OK

            sink.add_probe(Gst.PadProbeType.BUFFER, capture_image, None)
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
    if mode in ("preprocess", "imagedata") and name == "caps" and factory_name == "capsfilter":
        expected = (
            "video/x-raw(memory:NVMM),format=I420"
            if mode == "preprocess"
            else "video/x-raw(memory:NVMM),format=RGBA"
        )
        target = "filter" if mode == "preprocess" else "filter1"
        if element.get_name() == target and value.is_equal(Gst.Caps.from_string(expected)):
            value = Gst.Caps.from_string(
                "video/x-raw,format=I420" if mode == "preprocess" else "video/x-raw,format=RGBA"
            )
    return original_set_property(element, name, value)


Gst.ElementFactory.make = staticmethod(make)
Gst.Element.set_property = set_property
