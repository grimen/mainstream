# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Buffer / BufferProvider names from buffer.hpp + Flow inject/retrieve docs."""

from __future__ import annotations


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
        if data is None:
            self._data = b""
            self._empty = True
        elif isinstance(data, Buffer):
            self._data = data._data
            self._empty = data._empty
        elif isinstance(data, (bytes, bytearray, memoryview)):
            self._data = bytes(data)
            self._empty = False
        else:
            self._data = bytes(data)
            self._empty = False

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
