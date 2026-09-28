#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run both unchanged PyServiceMaker SONYC samples with a trained public model.

Usage: python3 run_sonyc_e2e.py /absolute/path/to/cmake-build
Requires Python torch/torchvision/onnx/numpy, HTTPS for the hash-pinned public
checkpoint, and a functioning MIGraphX or ORT backend.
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

ROOT = Path(__file__).resolve().parents[4]
SAMPLES = ROOT / "src/apps/reference_apps/pyservicemaker_sample_apps"
PUBLIC_TRANSFORM = (
    # Publisher preprocessing: librosa 0.11 centered Slaney log-mel, 694 hop.
    "melsdb,fft_length=2560,hop_size=694,dsp_window=hann,num_mels=128,"
    "sample_rate=44100,p2db_ref=(float)1.0,p2db_min_power=(float)1e-10,"
    "p2db_top_db=(float)80.0,frontend=(string)librosa,fmin=(float)20.0,"
    "frames_limit=(int)635"
)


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
        cache = Path(os.environ.get("SONYC_PUBLIC_CACHE", directory / "public-model-cache"))
        model_python = os.environ.get("SONYC_MODEL_PYTHON", sys.executable)
        subprocess.run(
            [
                model_python,
                str(Path(__file__).with_name("generate_sonyc_public.py")),
                str(directory),
                str(cache),
                str(flow / "config_infer_audio_sonyc.txt"),
            ],
            check=True,
            timeout=180,
        )
        wav = directory / "synthetic-11s.wav"
        make_wav(wav)
        env = os.environ.copy()
        env.update(
            {
                "GST_PLUGIN_PATH": str(build / "gst-plugins"),
                "PYTHONPATH": str(ROOT / "src/bindings"),
                "USE_NEW_NVSTREAMMUX": "yes",
                "MAINSTREAM_MXR_CACHE": os.environ.get(
                    "MAINSTREAM_MXR_CACHE", str(directory / "cache")
                ),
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
                    "--audio-transform",
                    PUBLIC_TRANSFORM,
                    str(wav),
                    str(wav),
                ],
                cwd=app,
                env=env,
                text=True,
                capture_output=True,
                timeout=360,
                check=False,
            )
            output = result.stdout + result.stderr
            found = re.findall(r"Audio inference batch \d+: ([^\n]+)", output)
            # Independent PyTorch + librosa reference: class 23, probability 0.8297516.
            labels = [line for line in found if "5_alert-signal" in line]
            if result.returncode != 0 or not labels:
                raise AssertionError(
                    f"{api}: exit={result.returncode}, labels={labels}; output tail:\n"
                    + "\n".join(output.splitlines()[-25:])
                )
            print(f"{api}: EOS, {len(found)} printed batches, trained model label 5_alert-signal")


if __name__ == "__main__":
    main(Path(sys.argv[1]))
