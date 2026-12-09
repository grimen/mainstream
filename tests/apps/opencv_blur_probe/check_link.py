#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""The blur hook lives in dsexample. The sample source stays unmodified."""
import shutil
import subprocess
import sys
from pathlib import Path


def main():
    plugin = Path(sys.argv[1])
    sample = Path(sys.argv[2])
    blob = plugin.read_bytes()
    text = sample.read_text(errors="replace")
    if b"pre-and-post-dsexample-rgba" not in blob or b"blur-objects requires OpenCV" not in blob:
        raise SystemExit("dsexample plugin does not contain the pad probe and blur path")
    if "MAINSTREAM_644" in text or "dsexample_blur" in text:
        raise SystemExit("sample source was modified for the probe")
    ldd = shutil.which("ldd")
    if ldd:
        out = subprocess.check_output([ldd, str(plugin)], text=True, errors="replace")
        if "libopencv_imgproc" not in out:
            raise SystemExit("gstdsexample.so is not linked to OpenCV imgproc")
    print("opencv_blur_probe_link: ok")


if __name__ == "__main__":
    main()
