# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""from nvidia import nvimgcodec — re-export the portable module."""

from nvimgcodec import (
    BackendKind,
    CodeStream,
    Decoder,
    Encoder,
    Image,
    ImageBufferKind,
    NvImageCodecException,
    as_image,
    as_images,
    available,
    backend,
    has_turbojpeg,
    has_vajpegdec,
)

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
