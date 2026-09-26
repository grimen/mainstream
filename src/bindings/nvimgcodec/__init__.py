# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Portable nvImageCodec Python surface (packet #210).

Matches the public job in https://docs.nvidia.com/cuda/nvimagecodec/ :
  Decoder().read(path) / decode(bytes) → Image with width/height
  Encoder().write(path, image) / encode(image, "jpeg")

JPEG via turbojpeg / VA vajpegdec. Does not load CUDA nvJPEG extras.
"""

from __future__ import annotations

import ctypes
import os
import pathlib

__all__ = (
    "BackendKind",
    "CodeStream",
    "Decoder",
    "Encoder",
    "Image",
    "ImageBufferKind",
    "NvImageCodecException",
    "as_image",
    "as_images",
    "available",
    "backend",
    "has_turbojpeg",
    "has_vajpegdec",
)

_lib = None


class NvImageCodecException(RuntimeError):
    pass


class ImageBufferKind:
    STRIDED_DEVICE = 1
    STRIDED_HOST = 2


class BackendKind:
    CPU_ONLY = 1
    GPU_ONLY = 2
    HYBRID_CPU_GPU = 3
    HW_GPU_ONLY = 4


class _CImage(ctypes.Structure):
    _fields_ = (
        ("width", ctypes.c_uint32),
        ("height", ctypes.c_uint32),
        ("channels", ctypes.c_uint32),
        ("stride", ctypes.c_uint32),
        ("data", ctypes.c_void_p),
        ("nbytes", ctypes.c_size_t),
    )


def _load():
    global _lib
    if _lib is not None:
        return _lib
    cands = []
    env = os.environ.get("NVIMGCODEC_LIB")
    if env:
        cands.append(pathlib.Path(env))
    here = pathlib.Path(__file__).resolve().parent
    shim = here / "_shim"
    if shim.is_dir():
        cands.extend(sorted(shim.glob("*nvimgcodec*")))
    repo = here.parents[2]
    build = repo / "build"
    if build.is_dir():
        cands.extend(sorted(build.rglob("libnvimgcodec.so")))
        cands.extend(sorted(build.rglob("libnvimgcodec.dylib")))
    for cand in cands:
        if cand.is_file() and cand.suffix in (".so", ".dylib", ".dll"):
            _lib = ctypes.CDLL(str(cand))
            break
    else:
        raise ImportError("libnvimgcodec not built (cmake --build build)")
    _lib.nvimgcodec_available.restype = ctypes.c_int
    _lib.nvimgcodec_has_turbojpeg.restype = ctypes.c_int
    _lib.nvimgcodec_has_vajpegdec.restype = ctypes.c_int
    _lib.nvimgcodec_backend.restype = ctypes.c_char_p
    _lib.nvimgcodec_jpeg_info.argtypes = (
        ctypes.c_void_p,
        ctypes.c_size_t,
        ctypes.POINTER(ctypes.c_uint32),
        ctypes.POINTER(ctypes.c_uint32),
    )
    _lib.nvimgcodec_jpeg_info.restype = ctypes.c_int
    _lib.nvimgcodec_decode_mem.argtypes = (
        ctypes.c_void_p,
        ctypes.c_size_t,
        ctypes.POINTER(_CImage),
    )
    _lib.nvimgcodec_decode_mem.restype = ctypes.c_int
    _lib.nvimgcodec_decode_file.argtypes = (ctypes.c_char_p, ctypes.POINTER(_CImage))
    _lib.nvimgcodec_decode_file.restype = ctypes.c_int
    _lib.nvimgcodec_encode_rgb.argtypes = (
        ctypes.c_void_p,
        ctypes.c_uint32,
        ctypes.c_uint32,
        ctypes.c_uint32,
        ctypes.c_int,
        ctypes.POINTER(ctypes.c_void_p),
        ctypes.POINTER(ctypes.c_size_t),
    )
    _lib.nvimgcodec_encode_rgb.restype = ctypes.c_int
    _lib.nvimgcodec_image_reset.argtypes = (ctypes.POINTER(_CImage),)
    _lib.nvimgcodec_image_reset.restype = None
    _lib.nvimgcodec_free.argtypes = (ctypes.c_void_p,)
    _lib.nvimgcodec_free.restype = None
    return _lib


def available() -> bool:
    return bool(_load().nvimgcodec_available())


def has_turbojpeg() -> bool:
    return bool(_load().nvimgcodec_has_turbojpeg())


def has_vajpegdec() -> bool:
    return bool(_load().nvimgcodec_has_vajpegdec())


def backend() -> str:
    name = _load().nvimgcodec_backend()
    return name.decode("ascii") if name else "none"


def _status_msg(st: int) -> str:
    names = {
        2: "invalid parameter",
        3: "bad JPEG codestream",
        4: "unsupported codec",
        6: "execution failed",
        10: "no turbojpeg/vajpegdec backend",
    }
    return names.get(st, f"nvimgcodec status {st}")


class Image:
    """Host RGB image. Public fields match nvImageCodec Image (width/height/shape)."""

    def __init__(self, width, height, data, channels=3, stride=None):
        self._width = int(width)
        self._height = int(height)
        self._channels = int(channels)
        raw = bytes(data)
        self._stride = int(stride if stride is not None else self._width * self._channels)
        packed = self._width * self._channels
        if self._width <= 0 or self._height <= 0 or self._channels <= 0:
            raise NvImageCodecException("Image: dimensions and channels must be positive")
        if self._stride < packed or len(raw) < (self._height - 1) * self._stride + packed:
            raise NvImageCodecException("Image: data does not cover the declared row layout")
        self._buf = (ctypes.c_ubyte * len(raw)).from_buffer_copy(raw)

    @property
    def width(self):
        return self._width

    @property
    def height(self):
        return self._height

    @property
    def num_channels(self):
        return self._channels

    @property
    def ndim(self):
        return 3

    @property
    def shape(self):
        return (self._height, self._width, self._channels)

    @property
    def dtype(self):
        return "uint8"

    @property
    def size(self):
        return len(self._buf)

    @property
    def strides(self):
        return (self._stride, self._channels, 1)

    @property
    def buffer_kind(self):
        return ImageBufferKind.STRIDED_HOST

    @property
    def sample_format(self):
        return {1: "I_Y", 2: "I_YA", 3: "I_RGB", 4: "I_RGBA"}.get(
            self._channels, "UNKNOWN"
        )

    @property
    def capacity(self):
        return len(self._buf)

    @property
    def device_id(self):
        return None

    @property
    def cuda_stream(self):
        return None

    def cpu(self):
        return self

    @property
    def __array_interface__(self):
        return {
            "version": 3,
            "typestr": "|u1",
            "shape": self.shape,
            "strides": self.strides,
            "data": (ctypes.addressof(self._buf), False),
        }


def as_image(obj) -> Image:
    """Copy a uint8 HWC host array, allowing padding between contiguous rows."""
    if isinstance(obj, Image):
        return obj
    iface = getattr(obj, "__array_interface__", None)
    if iface is None:
        raise NvImageCodecException("as_image: unsupported object")
    shape = tuple(iface.get("shape", ()))
    if len(shape) == 3:
        h, w, c = shape
    elif len(shape) == 2:
        h, w = shape
        c = 1
    else:
        raise NvImageCodecException("as_image: expected HWC array")
    h, w, c = int(h), int(w), int(c)
    if min(h, w, c) <= 0:
        raise NvImageCodecException("as_image: dimensions must be positive")
    if iface.get("typestr") not in ("|u1", "<u1", ">u1", "=u1"):
        raise NvImageCodecException("as_image: expected uint8 samples")
    packed = w * c
    strides = iface.get("strides")
    if strides is None:
        strides = (packed, c, 1) if len(shape) == 3 else (w, 1)
    if len(strides) != len(shape) or any(int(v) <= 0 for v in strides):
        raise NvImageCodecException("as_image: invalid strides")
    row_stride = int(strides[0])
    expected = (c, 1) if len(shape) == 3 else (1,)
    if tuple(int(v) for v in strides[1:]) != expected or row_stride < packed:
        raise NvImageCodecException("as_image: pixels must be contiguous within each row")
    data = iface.get("data")
    if not isinstance(data, tuple) or not data or not isinstance(data[0], int) or data[0] == 0:
        raise NvImageCodecException("as_image: missing host data pointer")
    addr = data[0]
    raw = b"".join(ctypes.string_at(addr + y * row_stride, packed) for y in range(h))
    return Image(w, h, raw, channels=c)


def as_images(sources) -> list[Image]:
    """Convert a sequence of host arrays to Images in the same order."""
    return [as_image(source) for source in sources]


def _image_from_c(cimg: _CImage) -> Image:
    n = int(cimg.nbytes)
    raw = ctypes.string_at(cimg.data, n)
    img = Image(cimg.width, cimg.height, raw, channels=cimg.channels, stride=cimg.stride)
    _load().nvimgcodec_image_reset(ctypes.byref(cimg))
    return img


class CodeStream:
    """Encoded bitstream; width/height from JPEG SOF (ITU-T T.81)."""

    def __init__(self, src):
        if isinstance(src, (bytes, bytearray, memoryview)):
            self._bytes = bytes(src)
            self._path = None
        else:
            self._path = os.fspath(src)
            self._bytes = pathlib.Path(self._path).read_bytes()
        w = ctypes.c_uint32()
        h = ctypes.c_uint32()
        buf = (ctypes.c_ubyte * len(self._bytes)).from_buffer_copy(self._bytes)
        st = _load().nvimgcodec_jpeg_info(buf, len(self._bytes), ctypes.byref(w), ctypes.byref(h))
        self._width = int(w.value) if st == 0 else 0
        self._height = int(h.value) if st == 0 else 0

    @property
    def width(self):
        return self._width

    @property
    def height(self):
        return self._height

    @property
    def size(self):
        return len(self._bytes)

    def tobytes(self):
        return self._bytes


class Decoder:
    def __init__(self, options=None, backends=None, **_kw):
        self.options = options
        self.backends = backends
        _load()

    def __enter__(self):
        return self

    def __exit__(self, _exc_type, _exc, _tb):
        return False

    def read(self, path):
        if isinstance(path, (list, tuple)):
            return [self.read(p) for p in path]
        if isinstance(path, CodeStream):
            return self.decode(path)
        p = os.fspath(path)
        cimg = _CImage()
        st = _load().nvimgcodec_decode_file(p.encode("utf-8"), ctypes.byref(cimg))
        if st != 0:
            raise NvImageCodecException(f"Decoder.read({p}): {_status_msg(st)}")
        return _image_from_c(cimg)

    def decode(self, data):
        if isinstance(data, (list, tuple)):
            return [self.decode(d) for d in data]
        if isinstance(data, CodeStream):
            data = data.tobytes()
        elif isinstance(data, (str, pathlib.Path)):
            return self.read(data)
        raw = bytes(data)
        buf = (ctypes.c_ubyte * len(raw)).from_buffer_copy(raw)
        cimg = _CImage()
        st = _load().nvimgcodec_decode_mem(buf, len(raw), ctypes.byref(cimg))
        if st != 0:
            raise NvImageCodecException(f"Decoder.decode: {_status_msg(st)}")
        return _image_from_c(cimg)


class Encoder:
    def __init__(self, options=None, backends=None, **_kw):
        self.options = options
        self.backends = backends
        _load()

    def __enter__(self):
        return self

    def __exit__(self, _exc_type, _exc, _tb):
        return False

    def encode(self, image, codec="jpeg", quality=90):
        if isinstance(image, (list, tuple)):
            return [self.encode(item, codec=codec, quality=quality) for item in image]
        if isinstance(codec, str):
            codec = codec.lstrip(".").lower()
        if codec not in ("jpg", "jpeg", "image/jpeg"):
            raise NvImageCodecException(f"unsupported codec {codec!r} (JPEG only)")
        img = as_image(image)
        if img.num_channels != 3:
            raise NvImageCodecException("Encoder.encode: JPEG input must be uint8 RGB")
        out = ctypes.c_void_p()
        n = ctypes.c_size_t()
        st = _load().nvimgcodec_encode_rgb(
            img._buf,
            img.width,
            img.height,
            img._stride,
            int(quality),
            ctypes.byref(out),
            ctypes.byref(n),
        )
        if st != 0:
            raise NvImageCodecException(f"Encoder.encode: {_status_msg(st)}")
        blob = ctypes.string_at(out, n.value)
        _load().nvimgcodec_free(out)
        return blob

    def write(self, path, image, codec=None, quality=90):
        if isinstance(path, (list, tuple)):
            if not isinstance(image, (list, tuple)) or len(path) != len(image):
                raise NvImageCodecException(
                    "Encoder.write: paths and images must have equal length"
                )
            return [self.write(p, img, codec=codec, quality=quality)
                    for p, img in zip(path, image)]
        p = os.fspath(path)
        if codec is None:
            ext = pathlib.Path(p).suffix.lstrip(".").lower() or "jpeg"
            codec = ext
        blob = self.encode(image, codec=codec, quality=quality)
        pathlib.Path(p).write_bytes(blob)
        return p
