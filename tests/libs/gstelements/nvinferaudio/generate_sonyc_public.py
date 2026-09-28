#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0 AND BSD-3-Clause
# SPDX-FileCopyrightText: 2026 mainstream contributors
# SPDX-FileCopyrightText: 2026 Jincheng Peng
"""Export a public SONYC-trained classifier for the DeepStream audio samples.

The BSD-3-Clause Task5Model architecture and checkpoint are published at
https://huggingface.co/JinchengPeng520QMUL/msc-urban-sound-tagging-models .
The input is [1, 1, 635, 128] log-mel frames; the 37 outputs are the sorted
SONYC-UST coarse and fine presence columns used by its training script.
No NVIDIA-distributed model or binary is read. The publisher's BSD-3-Clause
license text is preserved in SONYC-PUBLIC-LICENSE.txt beside this file.
"""

from __future__ import annotations

import argparse
import hashlib
import urllib.request
from pathlib import Path

import numpy as np
import onnx
import torch
import torch.nn as nn
from torchvision.models import mobilenet_v2

REPO = "https://huggingface.co/JinchengPeng520QMUL/msc-urban-sound-tagging-models/resolve/main/data"
ASSETS = {
    "model_system2": "639ad618d6cb5908ae65c1971e97914161a7532b1770461437542ba474e1ed1d",
    "channel_means.npy": "8e9530bc6dc2cea3df217c661387bd390a18ee3bebe7593179905ca598ead713",
    "channel_stds.npy": "ad4de6423d0cb7d97286483fb6f5bdeaf97ad21fec90ce3c60b83ae522d9f8ac",
}

# Sorted columns of the public SONYC-UST taxonomy, as in 01-parse-annotations.py
# and the pandas pivot in 06-scale-annos-system-2.py of the model repository.
LABELS = [
    "1-1_small-sounding-engine",
    "1-2_medium-sounding-engine",
    "1-3_large-sounding-engine",
    "1-X_engine-of-uncertain-size",
    "1_engine",
    "2-1_rock-drill",
    "2-2_jackhammer",
    "2-3_hoe-ram",
    "2-4_pile-driver",
    "2-X_other-unknown-impact-machinery",
    "2_machinery-impact",
    "3-1_non-machinery-impact",
    "3_non-machinery-impact",
    "4-1_chainsaw",
    "4-2_small-medium-rotating-saw",
    "4-3_large-rotating-saw",
    "4-X_other-unknown-powered-saw",
    "4_powered-saw",
    "5-1_car-horn",
    "5-2_car-alarm",
    "5-3_siren",
    "5-4_reverse-beeper",
    "5-X_other-unknown-alert-signal",
    "5_alert-signal",
    "6-1_stationary-music",
    "6-2_mobile-music",
    "6-3_ice-cream-truck",
    "6-X_music-from-uncertain-source",
    "6_music",
    "7-1_person-or-small-group-talking",
    "7-2_person-or-small-group-shouting",
    "7-3_large-crowd",
    "7-4_amplified-speech",
    "7-X_other-unknown-human-voice",
    "7_human-voice",
    "8-1_dog-barking-whining",
    "8_dog",
]


def asset(directory: Path, name: str) -> Path:
    path = directory / name
    expected = ASSETS[name]
    if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != expected:
        directory.mkdir(parents=True, exist_ok=True)
        with urllib.request.urlopen(f"{REPO}/{name}", timeout=90) as response:
            data = response.read()
        if hashlib.sha256(data).hexdigest() != expected:
            raise ValueError(f"public SONYC asset hash mismatch: {name}")
        path.write_bytes(data)
    return path


class Task5Model(nn.Module):
    """Published BSD-3-Clause Task5Model topology, with no pretrained download."""

    def __init__(self) -> None:
        super().__init__()
        self.bw2col = nn.Sequential(
            nn.BatchNorm2d(1),
            nn.Conv2d(1, 10, 1),
            nn.ReLU(),
            nn.Conv2d(10, 3, 1),
            nn.ReLU(),
        )
        self.mv2 = mobilenet_v2(weights=None)
        self.final = nn.Sequential(
            nn.Linear(1280, 512), nn.ReLU(), nn.BatchNorm1d(512), nn.Linear(512, 37)
        )

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        x = self.bw2col(x)
        x = self.mv2.features(x)
        x = x.max(dim=-1)[0].max(dim=-1)[0]
        return self.final(x)


class PublicSonyc(nn.Module):
    def __init__(self, weights: Path, means: Path, stds: Path) -> None:
        super().__init__()
        self.register_buffer("means", torch.from_numpy(np.load(means, allow_pickle=False)))
        self.register_buffer("stds", torch.from_numpy(np.load(stds, allow_pickle=False)))
        self.model = Task5Model()
        self.model.load_state_dict(torch.load(weights, map_location="cpu", weights_only=True))

    def forward(self, x: torch.Tensor) -> torch.Tensor:
        return torch.sigmoid(self.model((x - self.means) / self.stds))[0]


def generate(directory: Path, cache: Path, sample_config: Path) -> Path:
    if len(LABELS) != 37 or len(set(LABELS)) != 37:
        raise ValueError("SONYC model requires 37 ordered labels")
    directory.mkdir(parents=True, exist_ok=True)
    model_path = directory / "sonyc_public_system2.onnx"
    model = PublicSonyc(
        asset(cache, "model_system2"),
        asset(cache, "channel_means.npy"),
        asset(cache, "channel_stds.npy"),
    ).eval()
    torch.onnx.export(
        model,
        torch.zeros(1, 1, 635, 128),
        str(model_path),
        input_names=["input.1"],
        output_names=["output1"],
        opset_version=17,
        dynamo=False,
    )
    onnx.checker.check_model(str(model_path))
    label_path = directory / "audio_labels.txt"
    label_path.write_text("\n".join(LABELS) + "\n", encoding="utf-8")
    lines = []
    for line in sample_config.read_text(encoding="utf-8").splitlines():
        if line.startswith("onnx-file="):
            line = f"onnx-file={model_path}"
        elif line.startswith("labelfile-path="):
            line = f"labelfile-path={label_path}"
        elif line.startswith("num-detected-classes="):
            line = "num-detected-classes=37"
        lines.append(line)
    (directory / "config_infer_audio_sonyc.txt").write_text(
        "\n".join(lines) + "\n", encoding="utf-8"
    )
    return model_path


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("output_dir", type=Path)
    parser.add_argument("cache_dir", type=Path)
    parser.add_argument("sample_config", type=Path)
    args = parser.parse_args()
    print(
        generate(args.output_dir.resolve(), args.cache_dir.resolve(), args.sample_config.resolve())
    )
