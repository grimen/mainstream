#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run both unchanged PyServiceMaker SONYC samples to EOS with real ONNX output.

Usage: python3 run_sonyc_e2e.py /absolute/path/to/cmake-build
Requires Python onnx/numpy and a functioning MIGraphX or ORT backend.
"""

from __future__ import annotations

import math
import os
import re
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

from generate_sonyc_probe import LABELS, generate

ROOT = Path(__file__).resolve().parents[4]
SAMPLES = ROOT / "src/apps/reference_apps/pyservicemaker_sample_apps"


def make_wav(path: Path) -> None:
    with wave.open(str(path), "wb") as wav:
        wav.setnchannels(1)
        wav.setsampwidth(2)
        wav.setframerate(44100)
        for second in range(11):
            chunk = bytearray()
            for sample in range(44100):
                time = second + sample / 44100
                value = int(
                    12000
                    * (
                        math.sin(2 * math.pi * 440 * time)
                        + 0.35 * math.sin(2 * math.pi * 880 * time)
                    )
                )
                chunk.extend(struct.pack("<h", max(-32768, min(32767, value))))
            wav.writeframes(chunk)


def main(build: Path) -> None:
    build = build.resolve()
    plugin = build / "gst-plugins/gstnvinferaudio.so"
    if not plugin.is_file():
        raise FileNotFoundError(f"build nvinferaudio first: {plugin}")
    flow = SAMPLES / "flow_api/deepstream_audio_test_app"
    with tempfile.TemporaryDirectory(prefix="mainstream-sonyc-e2e-") as temp:
        directory = Path(temp)
        generate(directory, flow / "config_infer_audio_sonyc.txt")
        wav = directory / "synthetic-11s.wav"
        make_wav(wav)
        env = os.environ.copy()
        env.update(
            {
                "GST_PLUGIN_PATH": str(build / "gst-plugins"),
                "PYTHONPATH": str(ROOT / "src/bindings"),
                "USE_NEW_NVSTREAMMUX": "yes",
                "MAINSTREAM_MXR_CACHE": str(directory / "cache"),
            }
        )
        for api in ("flow_api", "pipeline_api"):
            app = SAMPLES / api / "deepstream_audio_test_app"
            result = subprocess.run(
                [
                    sys.executable,
                    "deepstream_audio_test.py",
                    "--infer-config",
                    str(directory / "config_infer_audio_sonyc.txt"),
                    str(wav),
                    str(wav),
                ],
                cwd=app,
                env=env,
                text=True,
                capture_output=True,
                timeout=120,
                check=False,
            )
            output = result.stdout + result.stderr
            found = re.findall(r"Audio inference batch \d+: ([^\n]+)", output)
            labels = [label for line in found for label in LABELS if label in line]
            if result.returncode != 0 or not labels:
                raise AssertionError(
                    f"{api}: exit={result.returncode}, labels={labels}; output tail:\n"
                    + "\n".join(output.splitlines()[-25:])
                )
            print(f"{api}: EOS, {len(found)} printed batches, model label {labels[0]}")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
