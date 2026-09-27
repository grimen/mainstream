# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Portable nvImageCodec Python surface (packets #210 and #389).

Matches the public job in https://docs.nvidia.com/cuda/nvimagecodec/ :
  Decoder().read(path) / decode(bytes) → Image with width/height
  Encoder().write(path, image) / encode(image, "jpeg")

JPEG via turbojpeg / VA, JPEG2000 and PNG via GStreamer, TIFF via libtiff.
Set NVIMGCODEC_DECODER_BACKEND and NVIMGCODEC_ENCODER_BACKEND independently to
"va" or "turbojpeg". NVIMGCODEC_BACKEND remains the legacy default for both.
No CUDA codec extras.
"""

from __future__ import annotations

import ctypes
import os
import pathlib
import struct
from enum import IntEnum

__all__ = (
    "BackendKind",
    "Backend",
    "ChromaSubsampling",
    "CodeStream",
    "ColorSpec",
    "DecodeParams",
    "Decoder",
    "EncodeParams",
    "Encoder",
    "Image",
    "ImageBufferKind",
    "JpegEncodeParams",
    "LoadHintPolicy",
    "NvImageCodecException",
    "QualityType",
    "Region",
    "SampleFormat",
    "as_image",
    "as_images",
    "available",
    "backend",
    "decoder_backend",
    "encoder_backend",
    "has_turbojpeg",
    "has_vajpegdec",
    "has_vajpegenc",
)

_lib = None


class NvImageCodecException(RuntimeError):
    pass


class ImageBufferKind(IntEnum):
    STRIDED_DEVICE = 1
    STRIDED_HOST = 2


class BackendKind(IntEnum):
    CPU_ONLY = 1
    GPU_ONLY = 2
    HYBRID_CPU_GPU = 3
    HW_GPU_ONLY = 4


class LoadHintPolicy(IntEnum):
    IGNORE = 0
    ADAPTIVE_MINIMIZE_IDLE_TIME = 1
    FIXED = 2


class ColorSpec(IntEnum):
    UNKNOWN = 0
    UNCHANGED = 0
    SRGB = 1
    GRAY = 2
    SYCC = 3


class SampleFormat(IntEnum):
    UNKNOWN = 0
    I_Y = 1
    I_YA = 2
    I_RGB = 3
    I_RGBA = 4


class ChromaSubsampling(IntEnum):
    CSS_444 = 1
    CSS_422 = 2
    CSS_420 = 3
    CSS_GRAY = 4


class QualityType(IntEnum):
    DEFAULT = 0
    LOSSLESS = 1
    QUALITY = 2
    QUANTIZATION_STEP = 3
    PSNR = 4
    SIZE_RATIO = 5


class Backend:
    def __init__(
        self,
        backend_kind=BackendKind.GPU_ONLY,
        load_hint=1.0,
        load_hint_policy=LoadHintPolicy.FIXED,
    ):
        self.backend_kind = BackendKind(backend_kind)
        self.load_hint = float(load_hint)
        self.load_hint_policy = LoadHintPolicy(load_hint_policy)
        if not 0 <= self.load_hint <= 1:
            raise ValueError("Backend load_hint must be in [0, 1]")


class DecodeParams:
    def __init__(
        self, apply_exif_orientation=True, color_spec=ColorSpec.SRGB, allow_any_depth=False
    ):
        self.apply_exif_orientation = bool(apply_exif_orientation)
        self.color_spec = ColorSpec(color_spec)
        self.allow_any_depth = bool(allow_any_depth)


class JpegEncodeParams:
    def __init__(self, progressive=False, optimized_huffman=False):
        self.progressive = bool(progressive)
        self.optimized_huffman = bool(optimized_huffman)


class EncodeParams:
    def __init__(
        self,
        quality_type=QualityType.DEFAULT,
        quality_value=0,
        color_spec=ColorSpec.UNKNOWN,
        chroma_subsampling=None,
        jpeg_encode_params=None,
        jpeg2k_encode_params=None,
        tile_width=None,
        tile_height=None,
    ):
        self.quality_type = QualityType(quality_type)
        self.quality_value = float(quality_value)
        self.color_spec = ColorSpec(color_spec)
        self.chroma_subsampling = (
            None if chroma_subsampling is None else ChromaSubsampling(chroma_subsampling)
        )
        self.jpeg_encode_params = jpeg_encode_params
        self.jpeg2k_encode_params = jpeg2k_encode_params
        self.tile_width = tile_width
        self.tile_height = tile_height


class Region:
    def __init__(self, *args, out_of_bounds_sample=0):
        if len(args) in (3, 5):
            *args, out_of_bounds_sample = args
        if len(args) == 4:
            start, end = args[:2], args[2:]
        elif len(args) == 2:
            start, end = args
        elif not args:
            start, end = (0, 0), (0, 0)
        else:
            raise TypeError("Region expects start_y, start_x, end_y, end_x")
        self.start = tuple(int(v) for v in start)
        self.end = tuple(int(v) for v in end)
        if len(self.start) != 2 or len(self.end) != 2:
            raise ValueError("Region expects two-dimensional coordinates")
        if args and any(e <= s for s, e in zip(self.start, self.end)):
            raise ValueError("Region end must exceed start")
        if isinstance(out_of_bounds_sample, (tuple, list)):
            if not 1 <= len(out_of_bounds_sample) <= 5:
                raise ValueError("out_of_bounds_samples requires 1 to 5 values")
            self.out_of_bounds_samples = [int(v) for v in out_of_bounds_sample]
        else:
            self.out_of_bounds_samples = [int(out_of_bounds_sample)] * 5
        if any(not 0 <= v <= 255 for v in self.out_of_bounds_samples):
            raise ValueError("uint8 out of bounds samples must be in [0, 255]")

    @property
    def ndim(self):
        return 2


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
    _lib.nvimgcodec_has_vajpegenc.restype = ctypes.c_int
    _lib.nvimgcodec_backend.restype = ctypes.c_char_p
    _lib.nvimgcodec_encoder_backend.restype = ctypes.c_char_p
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
    _lib.nvimgcodec_decode_mem_ex.argtypes = (
        ctypes.c_void_p,
        ctypes.c_size_t,
        ctypes.c_int,
        ctypes.POINTER(_CImage),
    )
    _lib.nvimgcodec_decode_mem_ex.restype = ctypes.c_int
    _lib.nvimgcodec_decode_mem_format.argtypes = (
        ctypes.c_void_p,
        ctypes.c_size_t,
        ctypes.c_int,
        ctypes.POINTER(_CImage),
    )
    _lib.nvimgcodec_decode_mem_format.restype = ctypes.c_int
    _lib.nvimgcodec_decode_mem_format_ex.argtypes = (
        ctypes.c_void_p,
        ctypes.c_size_t,
        ctypes.c_int,
        ctypes.c_uint32,
        ctypes.POINTER(_CImage),
    )
    _lib.nvimgcodec_decode_mem_format_ex.restype = ctypes.c_int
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
    _lib.nvimgcodec_encode_rgb_ex.argtypes = (
        ctypes.c_void_p,
        ctypes.c_uint32,
        ctypes.c_uint32,
        ctypes.c_uint32,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.POINTER(ctypes.c_void_p),
        ctypes.POINTER(ctypes.c_size_t),
    )
    _lib.nvimgcodec_encode_rgb_ex.restype = ctypes.c_int
    _lib.nvimgcodec_encode_rgb_format.argtypes = (
        ctypes.c_void_p,
        ctypes.c_uint32,
        ctypes.c_uint32,
        ctypes.c_uint32,
        ctypes.c_int,
        ctypes.POINTER(ctypes.c_void_p),
        ctypes.POINTER(ctypes.c_size_t),
    )
    _lib.nvimgcodec_encode_rgb_format.restype = ctypes.c_int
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


def has_vajpegenc() -> bool:
    return bool(_load().nvimgcodec_has_vajpegenc())


def backend() -> str:
    name = _load().nvimgcodec_backend()
    return name.decode("ascii") if name else "none"


def decoder_backend() -> str:
    return backend()


def encoder_backend() -> str:
    name = _load().nvimgcodec_encoder_backend()
    return name.decode("ascii") if name else "none"


def _requested_backend(direction: str) -> str | None:
    selected = os.environ.get(f"NVIMGCODEC_{direction.upper()}_BACKEND")
    return selected or os.environ.get("NVIMGCODEC_BACKEND")


def _status_msg(st: int, jpeg_direction: str | None = None) -> str:
    if st == 10 and jpeg_direction == "encode":
        selected = _requested_backend("encoder")
        if selected == "va":
            return "no vajpegenc backend"
        if selected == "turbojpeg":
            return "no turbojpeg backend"
        return "no turbojpeg/vajpegenc/jpegenc backend"
    if st == 10 and jpeg_direction == "decode":
        selected = _requested_backend("decoder")
        if selected == "va":
            return "no vajpegdec backend"
        if selected == "turbojpeg":
            return "no turbojpeg backend"
        return "no turbojpeg/vajpegdec/jpegdec backend"
    names = {
        2: "invalid parameter",
        3: "bad JPEG codestream",
        4: "unsupported codec",
        6: "execution failed",
        10: "missing codec backend",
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
        self._color_spec = ColorSpec.GRAY if self._channels == 1 else ColorSpec.SRGB

    def _replace(self, other):
        self._width = other._width
        self._height = other._height
        self._channels = other._channels
        self._stride = other._stride
        self._buf = other._buf
        self._color_spec = other._color_spec
        return self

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
        return {
            1: SampleFormat.I_Y,
            2: SampleFormat.I_YA,
            3: SampleFormat.I_RGB,
            4: SampleFormat.I_RGBA,
        }.get(self._channels, SampleFormat.UNKNOWN)

    @property
    def color_spec(self):
        return self._color_spec

    @property
    def precision(self):
        return 0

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


def as_image(obj, cuda_stream=0, *, sample_format=None, color_spec=None) -> Image:
    """Copy a uint8 HWC host array, allowing padding between contiguous rows."""
    if cuda_stream != 0:
        raise NvImageCodecException("CUDA streams are unavailable on the host backend")
    if isinstance(obj, Image):
        img = obj
        if sample_format is not None and SampleFormat(sample_format) != img.sample_format:
            raise NvImageCodecException("sample_format does not match host layout")
        if color_spec is not None:
            img._color_spec = ColorSpec(color_spec)
        return img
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
    img = Image(w, h, raw, channels=c)
    if sample_format is not None and SampleFormat(sample_format) != img.sample_format:
        raise NvImageCodecException("sample_format does not match host layout")
    if color_spec is not None:
        img._color_spec = ColorSpec(color_spec)
    return img


def as_images(sources, cuda_stream=0, *, sample_format=None, color_spec=None) -> list[Image]:
    """Convert a sequence of host arrays to Images in the same order."""
    return [
        as_image(source, cuda_stream, sample_format=sample_format, color_spec=color_spec)
        for source in sources
    ]


def _image_from_c(cimg: _CImage) -> Image:
    try:
        n = int(cimg.nbytes)
        raw = ctypes.string_at(cimg.data, n)
        return Image(cimg.width, cimg.height, raw, channels=cimg.channels, stride=cimg.stride)
    finally:
        _load().nvimgcodec_image_reset(ctypes.byref(cimg))


class CodeStream:
    """Encoded JPEG, JPEG2000, TIFF, or PNG stream with parsed dimensions."""

    def __init__(self, src=None, pin_memory=True):
        if src is None or isinstance(src, int):
            self._bytes = b""
            self._capacity = int(src or 0)
            if self._capacity < 0:
                raise ValueError("CodeStream capacity must be nonnegative")
        elif isinstance(src, (bytes, bytearray, memoryview)):
            self._bytes = bytes(src)
            self._capacity = len(self._bytes)
        elif hasattr(src, "__array_interface__"):
            arr = src.__array_interface__
            if (
                arr.get("typestr") not in ("|u1", "<u1", ">u1", "=u1")
                or len(arr.get("shape", ())) != 1
            ):
                raise NvImageCodecException("CodeStream expects a 1-D uint8 array")
            self._bytes = bytes(memoryview(src))
            self._capacity = len(self._bytes)
        else:
            self._bytes = pathlib.Path(os.fspath(src)).read_bytes()
            self._capacity = len(self._bytes)
        self._region = None
        self._image_idx = 0
        self._refresh()

    def _refresh(self):
        raw = self._bytes
        self._format = 0
        self._width = self._height = 0
        self._page_dimensions = []
        if raw.startswith(b"\x89PNG\r\n\x1a\n") and len(raw) >= 24:
            self._format = 4
            self._width, self._height = struct.unpack_from(">II", raw, 16)
            return
        if raw.startswith(b"\x00\x00\x00\x0cjP  \r\n\x87\n"):
            self._format = 2
            at = raw.find(b"ihdr")
            if at >= 4 and at + 12 <= len(raw):
                self._height, self._width = struct.unpack_from(">II", raw, at + 4)
            return
        if raw[:4] in (b"II*\x00", b"MM\x00*") and len(raw) >= 8:
            self._format = 3
            endian = "<" if raw[:2] == b"II" else ">"
            offset = struct.unpack_from(endian + "I", raw, 4)[0]
            visited = set()
            while offset and offset not in visited and offset + 2 <= len(raw):
                visited.add(offset)
                count = struct.unpack_from(endian + "H", raw, offset)[0]
                next_at = offset + 2 + 12 * count
                if next_at + 4 > len(raw):
                    break
                page_width = page_height = 0
                for index in range(count):
                    at = offset + 2 + 12 * index
                    tag, kind, number = struct.unpack_from(endian + "HHI", raw, at)
                    if tag in (256, 257) and number == 1 and kind in (3, 4):
                        value = struct.unpack_from(
                            endian + ("H" if kind == 3 else "I"), raw, at + 8
                        )[0]
                        if tag == 256:
                            page_width = value
                        else:
                            page_height = value
                self._page_dimensions.append((page_width, page_height))
                offset = struct.unpack_from(endian + "I", raw, next_at)[0]
            if self._page_dimensions:
                self._width, self._height = self._page_dimensions[0]
            return
        if not raw.startswith(b"\xff\xd8"):
            return
        self._format = 1
        w = ctypes.c_uint32()
        h = ctypes.c_uint32()
        buf = (ctypes.c_ubyte * len(raw)).from_buffer_copy(raw)
        st = _load().nvimgcodec_jpeg_info(buf, len(raw), ctypes.byref(w), ctypes.byref(h))
        self._width = int(w.value) if st == 0 else 0
        self._height = int(h.value) if st == 0 else 0

    def _replace(self, blob):
        self._bytes = bytes(blob)
        self._capacity = max(self._capacity, len(self._bytes))
        self._region = None
        self._image_idx = 0
        self._refresh()
        return self

    @property
    def width(self):
        return self._width

    @property
    def height(self):
        return self._height

    @property
    def size(self):
        return len(self._bytes)

    @property
    def capacity(self):
        return self._capacity

    @property
    def codec_name(self):
        return {1: "jpeg", 2: "jpeg2k", 3: "tiff", 4: "png"}.get(self._format, "")

    @property
    def num_images(self):
        return len(self._page_dimensions) if self._format == 3 else (1 if self._format else 0)

    @property
    def num_channels(self):
        return 3 if self._format else 0

    @property
    def precision(self):
        return 8 if self._format else 0

    @property
    def sample_format(self):
        return SampleFormat.I_RGB if self._format else SampleFormat.UNKNOWN

    @property
    def num_tiles_x(self):
        return 1 if self._format else 0

    @property
    def num_tiles_y(self):
        return 1 if self._format else 0

    @property
    def tile_width(self):
        return self._width

    @property
    def tile_height(self):
        return self._height

    @property
    def color_spec(self):
        return ColorSpec.SRGB

    @property
    def dtype(self):
        return "uint8"

    def tobytes(self):
        return self._bytes

    def __bytes__(self):
        return self._bytes

    def get_sub_code_stream(self, image_idx=0, region=None):
        if not 0 <= image_idx < self.num_images:
            raise NvImageCodecException("image index is outside the code stream")
        if region is not None and not isinstance(region, Region):
            raise TypeError("region must be a Region")
        sub = CodeStream(self._bytes)
        sub._region = region
        sub._image_idx = image_idx
        if sub._format == 3:
            sub._width, sub._height = sub._page_dimensions[image_idx]
        return sub


def _validate_executor(device_id, max_num_cpu_threads, backends, options):
    if int(device_id) != -1:
        raise NvImageCodecException("only host device_id=-1 is supported")
    if int(max_num_cpu_threads) < 0:
        raise ValueError("max_num_cpu_threads must be nonnegative")
    if backends is not None:
        for item in backends:
            if not isinstance(item, Backend):
                raise TypeError("backends must contain Backend instances")
            if item.backend_kind != BackendKind.CPU_ONLY:
                raise NvImageCodecException("only CPU_ONLY backends are supported")
    if not isinstance(options, str):
        raise TypeError("options must be a string")
    for option in options.split():
        key, sep, value = option.partition("=")
        if (
            not sep
            or key
            not in (
                "libjpeg_turbo_decoder:fast_idct",
                ":fast_idct",
                ":fancy_upsampling",
                "libjpeg_turbo_decoder:fancy_upsampling",
            )
            or value not in ("0", "1")
        ):
            raise NvImageCodecException(f"unsupported codec option {option!r}")


def _crop_image(img, region):
    if region is None:
        return img
    sy, sx = region.start
    ey, ex = region.end
    width, height, channels = ex - sx, ey - sy, img.num_channels
    if width <= 0 or height <= 0:
        raise NvImageCodecException("Region is empty")
    raw = bytearray(width * height * channels)
    fill = bytes(region.out_of_bounds_samples[:channels])
    if len(fill) < channels:
        fill += bytes(channels - len(fill))
    for y in range(height):
        source_y = sy + y
        for x in range(width):
            source_x = sx + x
            target = (y * width + x) * channels
            if 0 <= source_y < img.height and 0 <= source_x < img.width:
                source = source_y * img._stride + source_x * channels
                raw[target : target + channels] = img._buf[source : source + channels]
            else:
                raw[target : target + channels] = fill
    return Image(width, height, raw, channels)


def _exif_orientation(jpeg):
    """Read TIFF orientation from a JPEG APP1 marker; malformed metadata is ignored."""
    if jpeg[:2] != b"\xff\xd8":
        return 1
    pos = 2
    while pos + 4 <= len(jpeg) and jpeg[pos] == 0xFF:
        marker = jpeg[pos + 1]
        if marker == 0xDA:
            break
        length = int.from_bytes(jpeg[pos + 2 : pos + 4], "big")
        if length < 2 or pos + 2 + length > len(jpeg):
            break
        segment = jpeg[pos + 4 : pos + 2 + length]
        pos += 2 + length
        if marker != 0xE1 or not segment.startswith(b"Exif\x00\x00"):
            continue
        tiff = segment[6:]
        if len(tiff) < 8 or tiff[:2] not in (b"II", b"MM"):
            continue
        endian = "<" if tiff[:2] == b"II" else ">"
        if struct.unpack_from(endian + "H", tiff, 2)[0] != 42:
            continue
        offset = struct.unpack_from(endian + "I", tiff, 4)[0]
        if offset + 2 > len(tiff):
            continue
        count = struct.unpack_from(endian + "H", tiff, offset)[0]
        for index in range(count):
            entry = offset + 2 + 12 * index
            if entry + 12 > len(tiff):
                break
            tag, kind, n = struct.unpack_from(endian + "HHI", tiff, entry)
            if tag == 0x0112 and kind == 3 and n == 1:
                value = struct.unpack_from(endian + "H", tiff, entry + 8)[0]
                return value if 1 <= value <= 8 else 1
    return 1


def _orient_image(img, orientation):
    if orientation == 1:
        return img
    h, w, c = img.height, img.width, img.num_channels
    out_h, out_w = (w, h) if orientation >= 5 else (h, w)
    raw = bytearray(out_h * out_w * c)
    for y in range(out_h):
        for x in range(out_w):
            sy, sx = {
                2: (y, w - 1 - x),
                3: (h - 1 - y, w - 1 - x),
                4: (h - 1 - y, x),
                5: (x, y),
                6: (h - 1 - x, y),
                7: (h - 1 - x, w - 1 - y),
                8: (x, w - 1 - y),
            }[orientation]
            source = sy * img._stride + sx * c
            target = (y * out_w + x) * c
            raw[target : target + c] = img._buf[source : source + c]
    return Image(out_w, out_h, raw, c)


def _decode_color(img, params):
    if params is None or params.color_spec == ColorSpec.SRGB:
        return img
    if params.color_spec != ColorSpec.GRAY:
        raise NvImageCodecException("only SRGB and GRAY decode color specs are supported")
    if img.num_channels != 3:
        return img
    raw = bytes(img._buf)
    gray = bytes(
        (77 * raw[i] + 150 * raw[i + 1] + 29 * raw[i + 2] + 128) >> 8 for i in range(0, len(raw), 3)
    )
    return Image(img.width, img.height, gray, channels=1)


class Decoder:
    def __init__(self, device_id=-1, max_num_cpu_threads=0, backends=None, options=""):
        _validate_executor(device_id, max_num_cpu_threads, backends, options)
        self.device_id = int(device_id)
        self.max_num_cpu_threads = int(max_num_cpu_threads)
        self.options = options
        self.backends = backends
        self._flags = 0
        for option in options.split():
            key, _, value = option.partition("=")
            if key.endswith("fast_idct"):
                self._flags = (self._flags | 1) if value == "1" else (self._flags & ~1)
            elif key.endswith("fancy_upsampling"):
                self._flags = (self._flags & ~2) if value == "1" else (self._flags | 2)
        if self._flags and backend() != "turbojpeg":
            raise NvImageCodecException("JPEG decoder options require libjpeg-turbo")
        _load()

    def __enter__(self):
        return self

    def __exit__(self, _exc_type, _exc, _tb):
        return False

    def read(self, path, *, image=None, images=None, params=None, cuda_stream=0):
        if isinstance(path, (list, tuple)):
            if images is not None and len(images) != len(path):
                raise NvImageCodecException("images and paths must have equal length")
            return [
                self._decode_one(
                    p, None if images is None else images[i], params, cuda_stream, batch=True
                )
                for i, p in enumerate(path)
            ]
        if images is not None:
            raise TypeError("images is valid only for a batch")
        return self._decode_one(path, image, params, cuda_stream)

    def decode(self, data, *, image=None, images=None, params=None, cuda_stream=0):
        if isinstance(data, (list, tuple)):
            if images is not None and len(images) != len(data):
                raise NvImageCodecException("images and sources must have equal length")
            return [
                self._decode_one(
                    d, None if images is None else images[i], params, cuda_stream, batch=True
                )
                for i, d in enumerate(data)
            ]
        if images is not None:
            raise TypeError("images is valid only for a batch")
        return self._decode_one(data, image, params, cuda_stream)

    def _decode_one(self, data, image, params, cuda_stream, batch=False):
        if cuda_stream != 0:
            raise NvImageCodecException("CUDA streams are unavailable on the host backend")
        if params is not None and not isinstance(params, DecodeParams):
            raise TypeError("params must be DecodeParams")
        if image is not None and not isinstance(image, Image):
            raise TypeError("image must be Image")
        try:
            stream = data if isinstance(data, CodeStream) else CodeStream(data)
            raw = stream.tobytes()
        except (OSError, TypeError, ValueError) as exc:
            if batch:
                return None
            raise NvImageCodecException(f"Decoder input: {exc}") from exc
        buf = (ctypes.c_ubyte * len(raw)).from_buffer_copy(raw)
        cimg = _CImage()
        if stream._format == 1:
            st = _load().nvimgcodec_decode_mem_ex(buf, len(raw), self._flags, ctypes.byref(cimg))
        elif stream._format in (2, 3, 4) and not self._flags:
            st = _load().nvimgcodec_decode_mem_format_ex(
                buf, len(raw), stream._format, stream._image_idx, ctypes.byref(cimg)
            )
        else:
            st = 4
        if st != 0:
            if batch:
                return None
            direction = "decode" if stream._format == 1 else None
            raise NvImageCodecException(f"Decoder.decode: {_status_msg(st, direction)}")
        decoded = _crop_image(_image_from_c(cimg), stream._region)
        if params is None or params.apply_exif_orientation:
            decoded = _orient_image(decoded, _exif_orientation(raw))
        decoded = _decode_color(decoded, params)
        return image._replace(decoded) if image is not None else decoded


class Encoder:
    def __init__(self, device_id=-1, max_num_cpu_threads=0, backends=None, options=""):
        _validate_executor(device_id, max_num_cpu_threads, backends, options)
        if options:
            raise NvImageCodecException("encoder options are unavailable on the host backend")
        self.device_id = int(device_id)
        self.max_num_cpu_threads = int(max_num_cpu_threads)
        self.options = options
        self.backends = backends
        _load()

    def __enter__(self):
        return self

    def __exit__(self, _exc_type, _exc, _tb):
        return False

    def encode(
        self, image, codec="jpeg", *, code_stream_s=None, params=None, cuda_stream=0, quality=None
    ):
        if isinstance(image, (list, tuple)):
            if code_stream_s is not None and len(code_stream_s) != len(image):
                raise NvImageCodecException("code streams and images must have equal length")
            result = []
            for i, item in enumerate(image):
                try:
                    result.append(
                        self.encode(
                            item,
                            codec,
                            code_stream_s=(None if code_stream_s is None else code_stream_s[i]),
                            params=params,
                            cuda_stream=cuda_stream,
                            quality=quality,
                        )
                    )
                except NvImageCodecException:
                    result.append(None)
            return result
        if cuda_stream != 0:
            raise NvImageCodecException("CUDA streams are unavailable on the host backend")
        if params is not None and not isinstance(params, EncodeParams):
            raise TypeError("params must be EncodeParams")
        if code_stream_s is not None and not isinstance(code_stream_s, CodeStream):
            raise TypeError("code_stream_s must be CodeStream")
        if isinstance(codec, str):
            codec = codec.lstrip(".").lower()
        formats = {
            "jpg": 1,
            "jpeg": 1,
            "image/jpeg": 1,
            "jp2": 2,
            "jpeg2k": 2,
            "image/jp2": 2,
            "tif": 3,
            "tiff": 3,
            "image/tiff": 3,
            "png": 4,
            "image/png": 4,
        }
        if codec not in formats:
            raise NvImageCodecException(f"unsupported codec {codec!r}")
        format_id = formats[codec]
        img = as_image(image)
        if img.num_channels != 3:
            raise NvImageCodecException("Encoder.encode: input must be uint8 RGB")
        if format_id != 1:
            if quality is not None:
                raise NvImageCodecException("quality keyword is supported for JPEG only")
            if params is not None and (
                params.quality_type not in (QualityType.DEFAULT, QualityType.LOSSLESS)
                or params.color_spec not in (ColorSpec.UNKNOWN, ColorSpec.SRGB)
                or params.chroma_subsampling is not None
                or params.jpeg_encode_params is not None
                or params.jpeg2k_encode_params is not None
                or params.tile_width
                or params.tile_height
            ):
                raise NvImageCodecException("unsupported parameters for portable codec")
            out = ctypes.c_void_p()
            n = ctypes.c_size_t()
            st = _load().nvimgcodec_encode_rgb_format(
                img._buf,
                img.width,
                img.height,
                img._stride,
                format_id,
                ctypes.byref(out),
                ctypes.byref(n),
            )
            if st != 0:
                raise NvImageCodecException(f"Encoder.encode: {_status_msg(st)}")
            try:
                return (code_stream_s or CodeStream())._replace(ctypes.string_at(out, n.value))
            finally:
                _load().nvimgcodec_free(out)
        if params is not None:
            if params.quality_type == QualityType.QUALITY:
                quality = params.quality_value
            elif params.quality_type != QualityType.DEFAULT:
                raise NvImageCodecException("unsupported JPEG quality type")
            if params.color_spec not in (ColorSpec.UNKNOWN, ColorSpec.SRGB):
                raise NvImageCodecException("unsupported JPEG color spec")
            if params.chroma_subsampling not in (
                None,
                ChromaSubsampling.CSS_420,
                ChromaSubsampling.CSS_422,
                ChromaSubsampling.CSS_444,
            ):
                raise NvImageCodecException("unsupported JPEG chroma subsampling")
            if params.jpeg_encode_params is not None and not isinstance(
                params.jpeg_encode_params, JpegEncodeParams
            ):
                raise TypeError("jpeg_encode_params must be JpegEncodeParams")
            if params.jpeg2k_encode_params is not None or params.tile_width or params.tile_height:
                raise NvImageCodecException("JPEG2000 and tiling parameters are unavailable")
        quality = 90 if quality is None else int(quality)
        if not 1 <= quality <= 100:
            raise ValueError("JPEG quality must be in [1, 100]")
        chroma = {
            None: 0,
            ChromaSubsampling.CSS_420: 0,
            ChromaSubsampling.CSS_422: 1,
            ChromaSubsampling.CSS_444: 2,
        }[None if params is None else params.chroma_subsampling]
        jpeg_params = None if params is None else params.jpeg_encode_params
        flags = (1 if jpeg_params is not None and jpeg_params.progressive else 0) | (
            2 if jpeg_params is not None and jpeg_params.optimized_huffman else 0
        )
        if (flags or chroma) and encoder_backend() != "turbojpeg":
            raise NvImageCodecException("JPEG encode parameters require libjpeg-turbo")
        out = ctypes.c_void_p()
        n = ctypes.c_size_t()
        st = _load().nvimgcodec_encode_rgb_ex(
            img._buf,
            img.width,
            img.height,
            img._stride,
            quality,
            chroma,
            flags,
            ctypes.byref(out),
            ctypes.byref(n),
        )
        if st != 0:
            raise NvImageCodecException(f"Encoder.encode: {_status_msg(st, 'encode')}")
        blob = ctypes.string_at(out, n.value)
        _load().nvimgcodec_free(out)
        return (code_stream_s or CodeStream())._replace(blob)

    def write(self, path, image, codec=None, params=None, cuda_stream=0, quality=None):
        if isinstance(path, (list, tuple)):
            if not isinstance(image, (list, tuple)) or len(path) != len(image):
                raise NvImageCodecException(
                    "Encoder.write: paths and images must have equal length"
                )
            return [
                self.write(
                    p, img, codec=codec, params=params, cuda_stream=cuda_stream, quality=quality
                )
                for p, img in zip(path, image)
            ]
        p = os.fspath(path)
        if codec is None:
            ext = pathlib.Path(p).suffix.lstrip(".").lower() or "jpeg"
            codec = ext
        blob = self.encode(
            image, codec=codec, params=params, cuda_stream=cuda_stream, quality=quality
        )
        pathlib.Path(p).write_bytes(blob.tobytes())
        return p
