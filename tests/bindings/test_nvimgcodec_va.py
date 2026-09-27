# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Exclusive AMD/VA hardware gate for the portable nvImageCodec JPEG job.

Run with NVIMGCODEC_DECODER_BACKEND=va and
NVIMGCODEC_ENCODER_BACKEND=turbojpeg after Main reserves the device.
"""

import importlib
import os
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))
nic = importlib.import_module("nvidia.nvimgcodec")

# Extracted from the open 64x64 VA JPEG fixture in test_nvjpeg_va.c.
# The 32x24 census fixture is below the VA decoder's documented local limit.
FIXTURE = pathlib.Path(__file__).parents[1] / "libs/nvimgcodec/va_red_64x64.jpg"


def main():
    assert os.environ.get("NVIMGCODEC_DECODER_BACKEND") == "va"
    assert os.environ.get("NVIMGCODEC_ENCODER_BACKEND") == "turbojpeg"
    assert nic.decoder_backend() == "vajpegdec", "VA JPEG decoder factory required"
    assert nic.encoder_backend() == "turbojpeg", "libjpeg-turbo encoder required"
    image = nic.Decoder().read(FIXTURE)
    assert image.shape == (64, 64, 3)
    encoded = nic.Encoder().encode(image, "jpeg")
    assert encoded.tobytes()[:2] == b"\xff\xd8", "libjpeg-turbo JPEG encoder required"
    assert nic.Decoder().decode(encoded).shape == (64, 64, 3)
    print("nvimgcodec VA decode and libjpeg-turbo encode roundtrip passed")


if __name__ == "__main__":
    main()
