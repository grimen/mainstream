# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Buffer / BufferProvider names from buffer.hpp + Flow inject/retrieve docs."""

from __future__ import annotations

import ctypes


class _DLDevice(ctypes.Structure):
    _fields_ = [("device_type", ctypes.c_int), ("device_id", ctypes.c_int)]


class _DLDataType(ctypes.Structure):
    _fields_ = [("code", ctypes.c_uint8), ("bits", ctypes.c_uint8), ("lanes", ctypes.c_uint16)]


class _DLTensor(ctypes.Structure):
    _fields_ = [
        ("data", ctypes.c_void_p),
        ("device", _DLDevice),
        ("ndim", ctypes.c_int),
        ("dtype", _DLDataType),
        ("shape", ctypes.POINTER(ctypes.c_int64)),
        ("strides", ctypes.POINTER(ctypes.c_int64)),
        ("byte_offset", ctypes.c_uint64),
    ]


class _DLManagedTensor(ctypes.Structure):
    pass


_DLMANAGED_DESTRUCTOR = ctypes.CFUNCTYPE(None, ctypes.POINTER(_DLManagedTensor))
_DLManagedTensor._fields_ = [
    ("tensor", _DLTensor),
    ("manager_ctx", ctypes.c_void_p),
    ("destructor", _DLMANAGED_DESTRUCTOR),
]
_PY_INC_REF = ctypes.pythonapi.Py_IncRef
_PY_INC_REF.argtypes = [ctypes.py_object]
_PY_DEC_REF = ctypes.pythonapi.Py_DecRef
_PY_DEC_REF.argtypes = [ctypes.py_object]
_DLPACK_CAPSULE_DESTRUCTOR = ctypes.CFUNCTYPE(None, ctypes.c_void_p)
_CAPSULE_NEW = ctypes.pythonapi.PyCapsule_New
_CAPSULE_NEW.argtypes = [ctypes.c_void_p, ctypes.c_char_p, _DLPACK_CAPSULE_DESTRUCTOR]
_CAPSULE_NEW.restype = ctypes.py_object
_CAPSULE_GET_POINTER = ctypes.pythonapi.PyCapsule_GetPointer
_CAPSULE_GET_POINTER.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
_CAPSULE_GET_POINTER.restype = ctypes.c_void_p
_CAPSULE_IS_VALID = ctypes.pythonapi.PyCapsule_IsValid
_CAPSULE_IS_VALID.argtypes = [ctypes.c_void_p, ctypes.c_char_p]
_CAPSULE_IS_VALID.restype = ctypes.c_int
_GST_MINI_OBJECT_REF = ctypes.CDLL("libgstreamer-1.0.so.0").gst_mini_object_ref
_GST_MINI_OBJECT_REF.argtypes = [ctypes.c_void_p]
_GST_MINI_OBJECT_REF.restype = ctypes.c_void_p


@_DLMANAGED_DESTRUCTOR
def _release_managed(managed):
    owner = ctypes.cast(managed.contents.manager_ctx, ctypes.py_object)
    _PY_DEC_REF(owner)


@_DLPACK_CAPSULE_DESTRUCTOR
def _release_capsule(capsule):
    if _CAPSULE_IS_VALID(capsule, b"dltensor"):
        address = _CAPSULE_GET_POINTER(capsule, b"dltensor")
        if address:
            managed = ctypes.cast(address, ctypes.POINTER(_DLManagedTensor))
            _release_managed(managed)


class _DLPackExport:
    def __init__(self, holder):
        self.holder = holder
        _, shape, strides, capsule, _ = holder.view
        device = holder.device
        address = _CAPSULE_GET_POINTER(id(capsule), None)
        if not address:
            raise RuntimeError("NvBufSurface DLPack pointer is NULL")
        self.shape = (ctypes.c_int64 * len(shape))(*shape)
        self.strides = (ctypes.c_int64 * len(strides))(*strides)
        tensor = _DLTensor(
            data=address,
            device=_DLDevice(*device),
            ndim=len(shape),
            dtype=_DLDataType(code=1, bits=8, lanes=1),
            shape=self.shape,
            strides=self.strides,
            byte_offset=0,
        )
        self.managed = _DLManagedTensor(
            tensor=tensor, manager_ctx=None, destructor=_release_managed
        )

    def capsule(self):
        self.managed.manager_ctx = id(self)
        _PY_INC_REF(self)
        capsule = _CAPSULE_NEW(
            ctypes.addressof(self.managed),
            b"dltensor",
            _release_capsule,
        )
        if capsule is None:
            _PY_DEC_REF(self)
            raise RuntimeError("PyCapsule_New failed")
        return capsule


class _DLPackView:
    def __init__(self, view, owner):
        self.view = view
        self.owner = owner
        try:
            view.__cuda_array_interface__
            self.device = (10, 0)
        except AttributeError:
            self.device = (1, 0)

    def __dlpack_device__(self):
        return self.device

    def __dlpack__(self, stream=None, max_version=None, dl_device=None):
        _ = (stream, max_version, dl_device)
        return _DLPackExport(self).capsule()

    def __del__(self):
        unmap = getattr(self.view, "unmap", None)
        if callable(unmap):
            unmap()


class ColorFormat:
    RGB = "RGB"
    RGBA = "RGBA"
    NV12 = "NV12"
    I420 = "I420"
    BGR = "BGR"
    BGRx = "BGRx"


class Buffer:
    """Host payload. Empty ``Buffer()`` is EOS for BufferProvider.generate."""

    def __init__(self, data=None):
        self._gst_copy = None
        self._gst_owner = None
        self._gst_buffer = None

        if isinstance(data, ctypes.c_void_p):
            self._gst_buffer = _GST_MINI_OBJECT_REF(data)
            self._gst_copy = self._gst_buffer
        elif isinstance(data, Buffer):
            self._gst_buffer = data._gst_buffer
            self._gst_owner = data
        elif type(data).__module__.startswith("gi."):
            import gi

            gi.require_version("Gst", "1.0")
            from gi.repository import Gst

            if isinstance(data, Gst.Buffer):
                self._gst_buffer = data
        if data is None:
            self._data = b""
            self._empty = True
        elif isinstance(data, Buffer):
            self._data = data._data
            self._empty = data._empty
        elif isinstance(data, (bytes, bytearray, memoryview)):
            self._data = bytes(data)
            self._empty = False
        elif self._gst_buffer is not None:
            self._data = b""
            self._empty = False
        else:
            self._data = bytes(data)
            self._empty = False

    def __del__(self):
        if self._gst_copy is not None:
            import pyds_lite

            pyds_lite._test_gst_buffer_unref(self._gst_copy)

    @property
    def batch_meta(self):
        if self._gst_buffer is None:
            return None
        import pyds_lite

        from .metadata import BatchMetadata

        batch = pyds_lite.gst_buffer_get_nvds_batch_meta(hash(self._gst_buffer))
        return BatchMetadata(pyds_lite, batch) if batch is not None else None

    def extract(self, batch_id=0):
        if self._gst_buffer is None:
            raise ValueError("extract requires a GStreamer buffer")
        import pyds_lite

        view = pyds_lite.get_nvds_buf_surface_gpu(hash(self._gst_buffer), batch_id)
        return _DLPackView(view, self)

    @property
    def data(self) -> bytes:
        return self._data

    def __bool__(self) -> bool:
        return not self._empty

    def __len__(self) -> int:
        return 0 if self._empty else len(self._data)


class BufferProvider:
    """Subclass and implement generate(size) → Buffer. Empty Buffer is EOS."""

    def __init__(self):
        self.width = 0
        self.height = 0
        self.format = "RGB"
        self.framerate = 30
        self.device = "cpu"

    def generate(self, size):
        _ = size
        return Buffer()


class BufferRetriever:
    def consume(self, buffer):
        _ = buffer
        return 1


class Feeder:
    def __init__(self, name, provider):
        self.name = name
        self.provider = provider


class Receiver:
    def __init__(self, name, retriever):
        self.name = name
        self.retriever = retriever


class _HostTensor:
    """Portable tensor wrapper for the Service Maker BufferProvider contract."""

    def __init__(self, tensor):
        self._tensor = tensor

    def wrap(self, color_format):
        if color_format != ColorFormat.RGB:
            raise ValueError(f"host tensor wrap requires RGB, got {color_format!r}")
        tensor = self._tensor.detach().cpu().contiguous()
        if tensor.ndim != 3 or tensor.shape[2] != 3 or tensor.dtype != __import__("torch").uint8:
            raise ValueError("RGB tensor must have HWC shape and uint8 dtype")
        return Buffer(tensor.numpy().tobytes())


def as_tensor(obj, layout="HWC"):
    if layout != "HWC":
        raise ValueError("only HWC tensors are supported by the host buffer adapter")
    return _HostTensor(obj)
