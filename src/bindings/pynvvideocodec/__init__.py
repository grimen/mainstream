# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""PyNvVideoCodec subset over mainstream ``nvv4l2decoder`` / ``nvv4l2h264enc``.

NVIDIA import: ``import PyNvVideoCodec as nvc``
This tree:     ``import pynvvideocodec as nvc``

v1 documented subset (PyNvVideoCodec 2.1 names, VA/VCN backend):

  * ``SimpleDecoder`` / ``PyNvDecoder`` / ``CreateDecoder(path)`` — H.264
    annex-B or MP4 (when qtdemux exists) → host ``numpy`` frames
  * ``PyNvEncoder`` / ``CreateEncoder(width, height, fmt, usecpuinputbuffer)``
    — host frames → H.264 annex-B
  * ``Width`` / ``Height`` / ``DecodeSingleFrame`` / ``get_batch_frames``
  * ``Encode`` / ``EndEncode``

Out of v1: CUDA device frames, ThreadedDecoder, decode stats, HEVC/AV1,
vendored NVIDIA wheels. Uses GST_PLUGIN_PATH ``gstnvv4l2dec`` / ``gstnvv4l2enc``.
"""

from .decoder import CreateDecoder, PyNvDecoder, SimpleDecoder
from .encoder import CreateEncoder, PyNvEncoder


class cudaVideoCodec:
    H264 = "h264"
    HEVC = "hevc"
    AV1 = "av1"


class OutputColorType:
    NATIVE = "native"
    RGB = "rgb"
    RGBP = "rgbp"


__all__ = [
    "CreateDecoder",
    "CreateEncoder",
    "OutputColorType",
    "PyNvDecoder",
    "PyNvEncoder",
    "SimpleDecoder",
    "cudaVideoCodec",
]
