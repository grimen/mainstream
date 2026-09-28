#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Compare every element log-mel bin with the model publisher's librosa 0.11 frontend.

Usage: python verify_sonyc_frontend.py /absolute/path/to/cmake-build CACHE_DIR
Requires librosa==0.11.0, numpy, torch, torchvision, and the built C contract test.
"""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
import wave
from pathlib import Path

import librosa
import numpy as np
import torch
from generate_sonyc_public import LABELS, PublicSonyc, asset
from run_sonyc_e2e import make_wav


def main(build: Path, cache: Path) -> None:
    if librosa.__version__ != "0.11.0":
        raise RuntimeError("reference frontend requires the publisher's librosa==0.11.0")
    test = build.resolve() / "tests/libs/gstelements/nvinferaudio/test_nvinferaudio"
    with tempfile.TemporaryDirectory(prefix="sonyc-librosa-reference-") as temp:
        directory = Path(temp)
        dump = directory / "element-mel.bin"
        env = dict(os.environ, SONYC_MEL_DUMP=str(dump))
        subprocess.run(
            [str(test), "-p", "/nvinferaudio/librosa_sonyc_shape"],
            env=env,
            check=True,
            capture_output=True,
            text=True,
        )
        wav = directory / "synthetic-11s.wav"
        make_wav(wav)
        with wave.open(str(wav)) as sound:
            pcm = np.frombuffer(sound.readframes(441000), dtype="<i2")
        samples = pcm.astype(np.float32) / 32768.0
        reference = librosa.power_to_db(
            librosa.feature.melspectrogram(
                y=samples,
                sr=44100,
                n_fft=2560,
                hop_length=694,
                n_mels=128,
                fmin=20,
                fmax=22050,
            ),
            ref=1.0,
            amin=1e-10,
            top_db=80,
        ).T[:635]
        actual = np.fromfile(dump, dtype="<f4").reshape(635, 128)
        max_error = float(np.max(np.abs(actual - reference)))
        if max_error > 1e-4:
            raise AssertionError(f"librosa mel mismatch: max error {max_error:.8f} dB")

        cache = cache.resolve()
        model = PublicSonyc(
            asset(cache, "model_system2"),
            asset(cache, "channel_means.npy"),
            asset(cache, "channel_stds.npy"),
        ).eval()
        with torch.no_grad():
            expected = model(torch.from_numpy(reference[None, None])).numpy()
            observed = model(torch.from_numpy(actual[None, None])).numpy()
        best = int(expected.argmax())
        if best != 23 or LABELS[best] != "5_alert-signal" or int(observed.argmax()) != best:
            raise AssertionError("trained model's top class differs from reference")
        score_error = float(np.max(np.abs(expected - observed)))
        if score_error > 1e-4:
            raise AssertionError(f"trained model score mismatch: {score_error:.8f}")
        print(
            f"635x128 mel max error {max_error:.8f} dB; "
            f"class {best} {LABELS[best]} reference {expected[best]:.6f}, "
            f"element {observed[best]:.6f}"
        )


if __name__ == "__main__":
    main(Path(sys.argv[1]), Path(sys.argv[2]))
