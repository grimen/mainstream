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


def as_tensor(obj, layout="HWC"):
    _ = layout
    raise NotImplementedError("as_tensor (dlpack/CUDA) is out of pyservicemaker v1")
