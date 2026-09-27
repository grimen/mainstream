# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Small image-output subset for upstream samples when OpenCV is unavailable."""

import ctypes
import math

import numpy as np

COLOR_RGBA2BGRA = 0
COLOR_HSV2BGR = 1
NORM_MINMAX = 0
FONT_HERSHEY_SIMPLEX = 0


def cartToPolar(x, y):
    return np.hypot(x, y), np.mod(np.arctan2(y, x), 2 * math.pi)


def normalize(src, _dst, low, high, norm_type):
    if norm_type != NORM_MINMAX:
        raise ValueError("only min/max normalization is supported")
    src = np.asarray(src, dtype=np.float32)
    minimum, maximum = float(src.min()), float(src.max())
    if minimum == maximum:
        return np.full(src.shape, low, dtype=np.float32)
    return (src - minimum) * ((high - low) / (maximum - minimum)) + low


def cvtColor(image, mode):
    image = np.asarray(image)
    if mode == COLOR_RGBA2BGRA:
        return image[..., [2, 1, 0, 3]].copy()
    if mode != COLOR_HSV2BGR:
        raise ValueError("unsupported color conversion")
    hsv = image.astype(np.float32)
    hue = hsv[..., 0] * 2.0
    saturation = hsv[..., 1] / 255.0
    value = hsv[..., 2] / 255.0
    chroma = value * saturation
    intermediate = chroma * (1.0 - np.abs(np.mod(hue / 60.0, 2.0) - 1.0))
    zero = np.zeros_like(chroma)
    sector = np.floor(hue / 60.0).astype(int) % 6
    rgb = np.stack(
        (
            np.select(
                [sector == 0, sector == 1, sector == 2, sector == 3, sector == 4],
                [chroma, intermediate, zero, zero, intermediate],
                default=chroma,
            ),
            np.select(
                [sector == 0, sector == 1, sector == 2, sector == 3, sector == 4],
                [intermediate, chroma, chroma, intermediate, zero],
                default=zero,
            ),
            np.select(
                [sector == 0, sector == 1, sector == 2, sector == 3, sector == 4],
                [zero, zero, intermediate, chroma, chroma],
                default=intermediate,
            ),
        ),
        axis=-1,
    )
    return np.clip((rgb + (value - chroma)[..., None]) * 255, 0, 255).astype(np.uint8)[..., ::-1]


def _write_jpeg_with_gstreamer(path, bgr):
    import gi

    gi.require_version("Gst", "1.0")
    gi.require_version("GstVideo", "1.0")
    from gi.repository import Gst, GstVideo

    Gst.init(None)
    height, width = bgr.shape[:2]
    caps = Gst.Caps.from_string(
        f"video/x-raw,format=BGR,width={width},height={height},framerate=1/1"
    )
    info = GstVideo.VideoInfo.new_from_caps(caps)
    if info is None:
        return False
    stride = int(info.stride[0])
    pixels = np.zeros(int(info.size), dtype=np.uint8)
    for row in range(height):
        offset = int(info.offset[0]) + row * stride
        pixels[offset : offset + width * 3] = bgr[row].reshape(-1)
    pipeline = Gst.Pipeline.new("jpeg-output")
    source = Gst.ElementFactory.make("appsrc", "source")
    convert = Gst.ElementFactory.make("videoconvert", "convert")
    encoder = Gst.ElementFactory.make("jpegenc", "encoder")
    sink = Gst.ElementFactory.make("filesink", "sink")
    if not all((pipeline, source, convert, encoder, sink)):
        return False
    source.set_property("caps", caps)
    source.set_property("format", Gst.Format.TIME)
    encoder.set_property("quality", 85)
    sink.set_property("location", str(path))
    for element in (source, convert, encoder, sink):
        pipeline.add(element)
    if not (source.link(convert) and convert.link(encoder) and encoder.link(sink)):
        return False
    try:
        if pipeline.set_state(Gst.State.PLAYING) == Gst.StateChangeReturn.FAILURE:
            return False
        buffer = Gst.Buffer.new_wrapped(pixels.tobytes())
        buffer.pts = 0
        buffer.duration = Gst.SECOND
        if source.emit("push-buffer", buffer) != Gst.FlowReturn.OK:
            return False
        if source.emit("end-of-stream") != Gst.FlowReturn.OK:
            return False
        message = pipeline.get_bus().timed_pop_filtered(
            5 * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR
        )
        return message is not None and message.type == Gst.MessageType.EOS
    finally:
        pipeline.set_state(Gst.State.NULL)


def imwrite(path, image):
    pixels = np.clip(image, 0, 255).astype(np.uint8)
    if pixels.ndim != 3 or pixels.shape[2] < 3:
        return False
    bgr = np.ascontiguousarray(pixels[..., :3])
    height, width = bgr.shape[:2]
    try:
        jpeg = ctypes.CDLL("libturbojpeg.so.0")
    except OSError:
        return _write_jpeg_with_gstreamer(path, bgr)
    jpeg.tjInitCompress.restype = ctypes.c_void_p
    jpeg.tjCompress2.argtypes = [
        ctypes.c_void_p,
        ctypes.c_void_p,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.POINTER(ctypes.c_void_p),
        ctypes.POINTER(ctypes.c_ulong),
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
    ]
    jpeg.tjFree.argtypes = [ctypes.c_void_p]
    jpeg.tjDestroy.argtypes = [ctypes.c_void_p]
    handle = jpeg.tjInitCompress()
    encoded = ctypes.c_void_p()
    size = ctypes.c_ulong()
    try:
        result = jpeg.tjCompress2(
            handle,
            bgr.ctypes.data,
            width,
            width * 3,
            height,
            1,
            ctypes.byref(encoded),
            ctypes.byref(size),
            0,
            85,
            0,
        )
        if result:
            return False
        with open(path, "wb") as file:
            file.write(ctypes.string_at(encoded, size.value))
        return True
    finally:
        if encoded:
            jpeg.tjFree(encoded)
        jpeg.tjDestroy(handle)


def line(image, start, end, color, thickness=1):
    steps = max(abs(end[0] - start[0]), abs(end[1] - start[1]), 1)
    for step in range(steps + 1):
        x = round(start[0] + (end[0] - start[0]) * step / steps)
        y = round(start[1] + (end[1] - start[1]) * step / steps)
        radius = max(thickness // 2, 0)
        image[max(y - radius, 0) : y + radius + 1, max(x - radius, 0) : x + radius + 1] = color
    return image


def putText(image, *_args):
    return image
