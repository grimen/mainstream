# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Portable CV-CUDA Python surface (packet #209).

Matches DeepStream Libraries / CV-CUDA docs:
  t = cvcuda.as_tensor(image, "HWC")
  cvcuda.resize(t, (H, W, C), cvcuda.Interp.LINEAR)
  cvcuda.cvtcolor(t, cvcuda.ColorConversion.RGB2GRAY)
  cvcuda.normalize(t, base, scale)
  cvcuda.customcrop(t, cvcuda.RectI(x, y, w, h))

HIP kernels when a device exists; CPU fallback otherwise.
Does not load NVIDIA CUDA CV-CUDA.
"""

from __future__ import annotations

import ctypes
import os
import pathlib
from enum import IntEnum

__all__ = (
    "ColorConversion",
    "Interp",
    "NormalizeFlags",
    "RectI",
    "Stream",
    "Tensor",
    "TensorLayout",
    "Type",
    "as_tensor",
    "backend",
    "composite",
    "convertto",
    "crop",
    "customcrop",
    "cvtColor",
    "cvtcolor",
    "dilate",
    "erode",
    "flip",
    "gaussian",
    "hip_available",
    "normalize",
    "pad",
    "resize",
    "rotate90",
    "set_backend",
    "threshold",
    "warp_affine",
)

_lib = None


class CvcudaError(RuntimeError):
    pass


class Type(IntEnum):
    U8 = 0
    F32 = 1


class Interp(IntEnum):
    NEAREST = 0
    LINEAR = 1
    CUBIC = 2
    AREA = 3
    LANCZOS = 4
    WARP_INVERSE_MAP = 16


class ColorConversion(IntEnum):
    RGB2RGBA = 0
    RGBA2RGB = 1
    RGB2BGR = 4
    BGR2RGB = 4
    BGR2GRAY = 6
    RGB2GRAY = 7
    GRAY2BGR = 8
    GRAY2RGB = 8
    BGRA2GRAY = 10
    RGBA2GRAY = 11


class NormalizeFlags(IntEnum):
    SCALE_IS_STDDEV = 1


class TensorLayout:
    HWC = "HWC"
    NHWC = "NHWC"


class RectI:
    def __init__(self, x=0, y=0, width=0, height=0):
        self.x = int(x)
        self.y = int(y)
        self.width = int(width)
        self.height = int(height)


class Stream:
    def __init__(self):
        self.handle = 0
        self.id = 0

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False

    def sync(self):
        return None


class _CTensor(ctypes.Structure):
    _fields_ = (
        ("ndim", ctypes.c_int32),
        ("shape", ctypes.c_int32 * 4),
        ("dtype", ctypes.c_int32),
        ("layout", ctypes.c_int32),
        ("height", ctypes.c_int32),
        ("width", ctypes.c_int32),
        ("channels", ctypes.c_int32),
        ("batch", ctypes.c_int32),
        ("row_stride", ctypes.c_int32),
        ("device", ctypes.c_int32),
        ("own", ctypes.c_int32),
        ("data", ctypes.c_void_p),
        ("nbytes", ctypes.c_size_t),
    )


def _load():
    global _lib
    if _lib is not None:
        return _lib
    cands = []
    env = os.environ.get("CVCUDA_LIB")
    if env:
        cands.append(pathlib.Path(env))
    here = pathlib.Path(__file__).resolve().parent
    shim = here / "_shim"
    if shim.is_dir():
        cands.extend(sorted(shim.glob("*cvcuda*")))
    repo = here.parents[2]
    build = repo / "build"
    if build.is_dir():
        cands.extend(sorted(build.rglob("libcvcuda.so")))
        cands.extend(sorted(build.rglob("libcvcuda.dylib")))
    for cand in cands:
        if cand.is_file() and cand.suffix in (".so", ".dylib", ".dll"):
            _lib = ctypes.CDLL(str(cand))
            break
    else:
        raise ImportError("libcvcuda not built (cmake --build build)")
    _lib.cvcuda_hip_available.restype = ctypes.c_int
    _lib.cvcuda_set_backend.argtypes = (ctypes.c_int,)
    _lib.cvcuda_set_backend.restype = ctypes.c_int
    _lib.cvcuda_backend_id.restype = ctypes.c_int
    _lib.cvcuda_backend.restype = ctypes.c_char_p
    _lib.cvcuda_elem_size.argtypes = (ctypes.c_int,)
    _lib.cvcuda_elem_size.restype = ctypes.c_int
    _lib.cvcuda_tensor_alloc.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
    )
    _lib.cvcuda_tensor_alloc.restype = ctypes.c_int
    _lib.cvcuda_tensor_free.argtypes = (ctypes.POINTER(_CTensor),)
    _lib.cvcuda_tensor_free.restype = None
    _lib.cvcuda_tensor_copy.argtypes = (ctypes.POINTER(_CTensor), ctypes.POINTER(_CTensor))
    _lib.cvcuda_tensor_copy.restype = ctypes.c_int
    _lib.cvcuda_tensor_to_device.argtypes = (ctypes.POINTER(_CTensor), ctypes.POINTER(_CTensor))
    _lib.cvcuda_tensor_to_device.restype = ctypes.c_int
    _lib.cvcuda_tensor_to_host.argtypes = (ctypes.POINTER(_CTensor), ctypes.POINTER(_CTensor))
    _lib.cvcuda_tensor_to_host.restype = ctypes.c_int
    _lib.cvcuda_resize.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
    )
    _lib.cvcuda_resize.restype = ctypes.c_int
    _lib.cvcuda_cvtcolor.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.c_int,
    )
    _lib.cvcuda_cvtcolor.restype = ctypes.c_int
    _lib.cvcuda_customcrop.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
    )
    _lib.cvcuda_customcrop.restype = ctypes.c_int
    _lib.cvcuda_normalize.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_int,
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_float,
        ctypes.c_float,
        ctypes.c_float,
    )
    _lib.cvcuda_normalize.restype = ctypes.c_int
    _lib.cvcuda_convertto.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.c_int,
        ctypes.c_float,
        ctypes.c_float,
    )
    _lib.cvcuda_convertto.restype = ctypes.c_int
    _lib.cvcuda_gaussian.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.c_int,
        ctypes.c_float,
    )
    _lib.cvcuda_gaussian.restype = ctypes.c_int
    _lib.cvcuda_composite.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
    )
    _lib.cvcuda_composite.restype = ctypes.c_int
    _lib.cvcuda_warp_affine.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(ctypes.c_float),
        ctypes.c_int,
    )
    _lib.cvcuda_warp_affine.restype = ctypes.c_int
    _lib.cvcuda_flip.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.c_int,
    )
    _lib.cvcuda_flip.restype = ctypes.c_int
    _lib.cvcuda_rotate90.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.c_int,
    )
    _lib.cvcuda_rotate90.restype = ctypes.c_int
    _lib.cvcuda_threshold.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.c_int,
        ctypes.c_int,
    )
    _lib.cvcuda_threshold.restype = ctypes.c_int
    _lib.cvcuda_erode.argtypes = (ctypes.POINTER(_CTensor), ctypes.POINTER(_CTensor))
    _lib.cvcuda_erode.restype = ctypes.c_int
    _lib.cvcuda_dilate.argtypes = (ctypes.POINTER(_CTensor), ctypes.POINTER(_CTensor))
    _lib.cvcuda_dilate.restype = ctypes.c_int
    _lib.cvcuda_pad.argtypes = (
        ctypes.POINTER(_CTensor),
        ctypes.POINTER(_CTensor),
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
        ctypes.c_int,
    )
    _lib.cvcuda_pad.restype = ctypes.c_int
    return _lib


def _check(st, what):
    if st != 0:
        raise CvcudaError(f"{what}: status {st}")


def hip_available() -> bool:
    return bool(_load().cvcuda_hip_available())


def set_backend(name):
    names = {"auto": 0, "cpu": 1, "hip": 2}
    if isinstance(name, str):
        key = name.lower()
        if key not in names:
            raise CvcudaError(f"unknown backend {name!r}")
        name = names[key]
    _check(_load().cvcuda_set_backend(int(name)), "set_backend")


def backend() -> str:
    name = _load().cvcuda_backend()
    return name.decode("ascii") if name else "cpu"


class Tensor:
    def __init__(self, shape=None, dtype=None, layout="HWC", _ct=None):
        if _ct is not None:
            self._ct = _ct
            return
        _load()
        if dtype is None:
            dtype = Type.U8
        dtype = int(dtype)
        if shape is None:
            raise CvcudaError("Tensor: shape required")
        shp = tuple(int(x) for x in shape)
        if len(shp) == 3:
            h, w, c = shp
        elif len(shp) == 2:
            h, w, c = shp[0], shp[1], 1
        else:
            raise CvcudaError("Tensor: expected HWC shape")
        self._ct = _CTensor()
        _check(
            _load().cvcuda_tensor_alloc(ctypes.byref(self._ct), h, w, c, dtype, 0),
            "Tensor.alloc",
        )
        self._layout = layout or "HWC"

    def __del__(self):
        ct = getattr(self, "_ct", None)
        if ct is not None and ct.own and ct.data:
            try:
                _load().cvcuda_tensor_free(ctypes.byref(ct))
            except Exception:
                pass

    @property
    def height(self):
        return int(self._ct.height)

    @property
    def width(self):
        return int(self._ct.width)

    @property
    def channels(self):
        return int(self._ct.channels)

    @property
    def shape(self):
        return (self.height, self.width, self.channels)

    @property
    def ndim(self):
        return 3

    @property
    def dtype(self):
        return Type(int(self._ct.dtype))

    @property
    def layout(self):
        return getattr(self, "_layout", "HWC")

    @property
    def device(self):
        return int(self._ct.device)

    def cpu(self):
        if self._ct.device == 0:
            return self
        dst = _CTensor()
        _check(_load().cvcuda_tensor_to_host(ctypes.byref(self._ct), ctypes.byref(dst)), "cpu")
        return Tensor(_ct=dst)

    def cuda(self):
        if not hip_available():
            return self.cpu()
        if self._ct.device == 1:
            return self
        dst = _CTensor()
        _check(_load().cvcuda_tensor_to_device(ctypes.byref(self._ct), ctypes.byref(dst)), "cuda")
        return Tensor(_ct=dst)

    def __bytes__(self):
        host = self.cpu()
        es = 4 if int(host._ct.dtype) == Type.F32 else 1
        packed = host.width * host.channels * es
        if host._ct.row_stride == packed:
            return ctypes.string_at(host._ct.data, host._ct.nbytes)
        out = bytearray()
        for y in range(host.height):
            out.extend(ctypes.string_at(host._ct.data + y * host._ct.row_stride, packed))
        return bytes(out)

    @property
    def __array_interface__(self):
        host = self.cpu()
        es = 4 if int(host._ct.dtype) == Type.F32 else 1
        return {
            "version": 3,
            "typestr": "<f4" if es == 4 else "|u1",
            "shape": host.shape,
            "strides": (host._ct.row_stride, host.channels * es, es),
            "data": (host._ct.data, False),
        }


def as_tensor(obj, layout="HWC", shape=None, dtype=None):
    if isinstance(obj, Tensor):
        return obj
    _load()
    iface = getattr(obj, "__array_interface__", None)
    if iface:
        shp = tuple(iface["shape"])
        if len(shp) == 3:
            h, w, c = shp
        elif len(shp) == 2:
            h, w, c = shp[0], shp[1], 1
        else:
            raise CvcudaError("as_tensor: expected HWC array")
        typestr = iface.get("typestr", "|u1")
        dt = Type.F32 if "f" in typestr else Type.U8
        addr, _ro = iface["data"]
        es = 4 if dt == Type.F32 else 1
        n = int(h) * int(w) * int(c) * es
        raw = ctypes.string_at(addr, n)
        return as_tensor(raw, layout, shape=(h, w, c), dtype=dt)
    raw = bytes(obj) if not isinstance(obj, (bytes, bytearray, memoryview)) else bytes(obj)
    if shape is None:
        raise CvcudaError("as_tensor: shape required for bytes")
    h, w, c = int(shape[0]), int(shape[1]), int(shape[2]) if len(shape) > 2 else 1
    if dtype is None:
        dtype = Type.U8
    t = Tensor((h, w, c), dtype=dtype, layout=layout)
    n = min(len(raw), int(t._ct.nbytes))
    ctypes.memmove(t._ct.data, raw, n)
    return t


def _as(obj) -> Tensor:
    return obj if isinstance(obj, Tensor) else as_tensor(obj)


def resize(src, shape, interp=Interp.LINEAR, stream=None, **_kw):
    t = _as(src)
    shp = tuple(int(x) for x in shape)
    if len(shp) >= 3:
        dh, dw = shp[0], shp[1]
    else:
        dh, dw = shp[0], shp[1]
    dst = _CTensor()
    _check(
        _load().cvcuda_resize(ctypes.byref(t._ct), ctypes.byref(dst), dh, dw, int(interp)),
        "resize",
    )
    return Tensor(_ct=dst)


def cvtcolor(src, code, stream=None, **_kw):
    t = _as(src)
    dst = _CTensor()
    _check(_load().cvcuda_cvtcolor(ctypes.byref(t._ct), ctypes.byref(dst), int(code)), "cvtcolor")
    return Tensor(_ct=dst)


cvtColor = cvtcolor


def customcrop(src, rect, stream=None, **_kw):
    t = _as(src)
    dst = _CTensor()
    _check(
        _load().cvcuda_customcrop(
            ctypes.byref(t._ct),
            ctypes.byref(dst),
            int(rect.x),
            int(rect.y),
            int(rect.width),
            int(rect.height),
        ),
        "customcrop",
    )
    return Tensor(_ct=dst)


crop = customcrop


def _fseq(v):
    if v is None:
        return (ctypes.c_float * 1)(0.0), 0
    seq = list(v)
    arr = (ctypes.c_float * max(1, len(seq)))(*[float(x) for x in seq] or [0.0])
    return arr, len(seq)


def normalize(
    src,
    base,
    scale,
    flags=None,
    globalscale=1.0,
    globalshift=0.0,
    epsilon=0.0,
    stream=None,
    **_kw,
):
    t = _as(src)
    b, nb = _fseq(base)
    s, ns = _fseq(scale)
    dst = _CTensor()
    _check(
        _load().cvcuda_normalize(
            ctypes.byref(t._ct),
            ctypes.byref(dst),
            b,
            nb,
            s,
            ns,
            0 if flags is None else int(flags),
            float(globalscale),
            float(globalshift),
            float(epsilon),
        ),
        "normalize",
    )
    return Tensor(_ct=dst)


def convertto(src, dtype, scale=1.0, offset=0.0, stream=None, **_kw):
    t = _as(src)
    dst = _CTensor()
    _check(
        _load().cvcuda_convertto(
            ctypes.byref(t._ct), ctypes.byref(dst), int(dtype), float(scale), float(offset)
        ),
        "convertto",
    )
    return Tensor(_ct=dst)


def gaussian(src, kernel_size=(3, 3), sigma=(0.0, 0.0), stream=None, **_kw):
    t = _as(src)
    if isinstance(kernel_size, (list, tuple)):
        ksize = int(kernel_size[0])
    else:
        ksize = int(kernel_size)
    if isinstance(sigma, (list, tuple)):
        sig = float(sigma[0])
    else:
        sig = float(sigma)
    dst = _CTensor()
    _check(_load().cvcuda_gaussian(ctypes.byref(t._ct), ctypes.byref(dst), ksize, sig), "gaussian")
    return Tensor(_ct=dst)


def composite(foreground, background, fgmask, outchannels=None, stream=None, **_kw):
    fg, bg, m = _as(foreground), _as(background), _as(fgmask)
    dst = _CTensor()
    _check(
        _load().cvcuda_composite(
            ctypes.byref(fg._ct), ctypes.byref(bg._ct), ctypes.byref(m._ct), ctypes.byref(dst)
        ),
        "composite",
    )
    return Tensor(_ct=dst)


def warp_affine(src, xform, flags=Interp.LINEAR, stream=None, **_kw):
    t = _as(src)
    vals = [float(x) for x in list(xform)]
    if len(vals) < 6:
        raise CvcudaError("warp_affine: need 6-element 2x3 matrix")
    arr = (ctypes.c_float * 6)(*vals[:6])
    dst = _CTensor()
    _check(
        _load().cvcuda_warp_affine(ctypes.byref(t._ct), ctypes.byref(dst), arr, int(flags)),
        "warp_affine",
    )
    return Tensor(_ct=dst)


def flip(src, flip_code, stream=None, **_kw):
    """flip_code 0 vertical, >0 horizontal, <0 both. U8 HWC, channels 1..4."""
    t = _as(src)
    dst = _CTensor()
    _check(_load().cvcuda_flip(ctypes.byref(t._ct), ctypes.byref(dst), int(flip_code)), "flip")
    return Tensor(_ct=dst)


def rotate90(src, k, stream=None, **_kw):
    """k in {1, 2, 3}: counterclockwise quarter turns. k=1 and k=3 swap H and W."""
    t = _as(src)
    dst = _CTensor()
    _check(_load().cvcuda_rotate90(ctypes.byref(t._ct), ctypes.byref(dst), int(k)), "rotate90")
    return Tensor(_ct=dst)


def threshold(src, thresh, maxval, stream=None, **_kw):
    """Binary: dst = src > thresh ? maxval : 0, per channel. maxval in 0..255."""
    t = _as(src)
    dst = _CTensor()
    _check(
        _load().cvcuda_threshold(ctypes.byref(t._ct), ctypes.byref(dst), int(thresh), int(maxval)),
        "threshold",
    )
    return Tensor(_ct=dst)


def erode(src, stream=None, **_kw):
    """3x3 rectangular erode (per-channel min, replicate border). U8, 1 or 3 channels."""
    t = _as(src)
    dst = _CTensor()
    _check(_load().cvcuda_erode(ctypes.byref(t._ct), ctypes.byref(dst)), "erode")
    return Tensor(_ct=dst)


def dilate(src, stream=None, **_kw):
    """3x3 rectangular dilate (per-channel max, replicate border). U8, 1 or 3 channels."""
    t = _as(src)
    dst = _CTensor()
    _check(_load().cvcuda_dilate(ctypes.byref(t._ct), ctypes.byref(dst)), "dilate")
    return Tensor(_ct=dst)


def pad(src, top, bottom, left, right, value=0, stream=None, **_kw):
    """Constant border. Pads >= 0, value in 0..255 applied to every channel."""
    t = _as(src)
    dst = _CTensor()
    _check(
        _load().cvcuda_pad(
            ctypes.byref(t._ct),
            ctypes.byref(dst),
            int(top),
            int(bottom),
            int(left),
            int(right),
            int(value),
        ),
        "pad",
    )
    return Tensor(_ct=dst)
