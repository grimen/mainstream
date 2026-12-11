#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Oracles accept the upstream callbacks' output formats."""

from __future__ import annotations

import argparse
import contextlib
import io
import subprocess
from pathlib import Path
from unittest import mock

from test_no_eos_only import load

FRAME = "Frame Number= 7 Number of Objects= 2 Vehicle_count= 1 Person_count= 1"
SAMPLE_PROBES = {
    "deepstream-test1": FRAME,
    "deepstream-test2": FRAME,
    "deepstream-test3": FRAME,
    "deepstream-test4": "Frame Number = 7 Vehicle Count = 1 Person Count = 1",
    "deepstream-test1-usbcam": "Frame Number= 7 Number of Objects= 0",
    "deepstream-test1-rtsp-out": (
        f"{FRAME}\n*** DeepStream: Launched RTSP Streaming at rtsp://localhost:8554/ds-test ***"
    ),
    "deepstream-imagedata-multistream": FRAME,
    "deepstream-segmentation": "Frame Number =  0  Mask shape =  (2, 2)",
    "deepstream-nvdsanalytics": (
        "Frame Number= 7 stream id= 0 Number of Objects= 2 Vehicle_count= 1 Person_count= 1"
    ),
    "deepstream-opticalflow": "Frame Number= 7",
    "deepstream-demux-multi-in-multi-out": "\n".join(
        f"Frame Number= {frame} Number of Objects= 0 Vehicle_count= 0 Person_count= 0"
        for frame in range(32)
        for _ in range(2)
    ),
    "deepstream-preprocess-test": ("Frame Number= 7 Number of Objects= 2\nframe 7 src 0 roi 0"),
    "deepstream-custom-binding-test": (
        "custom meta structId::  7\ncustom meta msg::  test message 7\ncustom meta sampleInt::  8"
    ),
    "runtime_source_add_delete": "source-bin-00\n"
    + "\n".join(
        ["Calling Start 1", "Calling Start 2", "Calling Start 3"]
        + [f"Calling Stop {source}" for source in range(4)]
    ),
}


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path, required=True)
    args = parser.parse_args()
    repo = args.repo.resolve()

    samples = load(repo, "python_samples", "test_python_samples.py")
    base = (
        "PYTHON_SAMPLES_HIP name=AMD Radeon RX 7900 XT arch=gfx1100 "
        "pciDeviceID=0x744c integrated=0\n"
        'creating element "vah264dec"\n'
        'creating element "v4l2src"\n'
        "End-of-stream\nAll sources stopped quitting\n"
    )
    assert set(SAMPLE_PROBES) == set(samples.SCRIPTS)
    with contextlib.redirect_stdout(io.StringIO()):
        for app, probe in SAMPLE_PROBES.items():
            samples.check_output(app, f"{base}{probe}\n")

        remainder = load(repo, "python_remainder", "test_python_remainder.py")
        base = f'{remainder.HIP_LINE}\ncreating element "vah264dec"\nEnd-of-stream\n'
        probes = {
            "redaction": ("Frame Number= 7 Number of Objects= 3 Face_count= 1 Person_count= 2"),
            "segmask": "Frame Number= 7 Number of Objects= 2",
            "rtsp-in-rtsp-out": ("Launched RTSP Streaming\nFrame Number= 31 Number of Objects= 2"),
        }
        for app, probe in probes.items():
            remainder.check(app, f"{base}{probe}\n")

        cupy = load(repo, "cupy_multistream", "test_cupy_multistream.py")
        output = (
            f"{cupy.HIP_LINE}\n"
            'creating element "vah264dec"\n'
            "End-of-stream\nExiting app\n"
            "Frame Number= 7 Number of Objects= 2\n"
        )
        imported = subprocess.CompletedProcess(
            args=["python3"],
            returncode=0,
            stdout="/usr/lib/python3/site-packages/cupy/__init__.py\n",
            stderr="",
        )
        with mock.patch.object(cupy.subprocess, "run", return_value=imported):
            cupy.check(output, {})
    print("PYTHON_APP_LAUNCHERS_PROBE_FORMATS accepted representative output for 18 applications")


if __name__ == "__main__":
    main()
