#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Generate a reproducible SONYC-interface ONNX probe for live backend tests.

This is an input-dependent spectral probe, not a trained SONYC classifier.
The 8 coarse and 23 named fine labels come from the public SONYC-UST taxonomy:
https://zenodo.org/records/3966543 (dcase-ust-taxonomy.yaml).
The DeepStream sample's public model interface is FP32 [N,1,635,128] -> 31.
"""

from __future__ import annotations

import argparse
from pathlib import Path

import numpy as np
import onnx
from onnx import TensorProto, helper, numpy_helper

LABELS = [
    "1_engine",
    "2_machinery-impact",
    "3_non-machinery-impact",
    "4_powered-saw",
    "5_alert-signal",
    "6_music",
    "7_human-voice",
    "8_dog",
    "1-1_small-sounding-engine",
    "1-2_medium-sounding-engine",
    "1-3_large-sounding-engine",
    "2-1_rock-drill",
    "2-2_jackhammer",
    "2-3_hoe-ram",
    "2-4_pile-driver",
    "3-1_non-machinery-impact",
    "4-1_chainsaw",
    "4-2_small-medium-rotating-saw",
    "4-3_large-rotating-saw",
    "5-1_car-horn",
    "5-2_car-alarm",
    "5-3_siren",
    "5-4_reverse-beeper",
    "6-1_stationary-music",
    "6-2_mobile-music",
    "6-3_ice-cream-truck",
    "7-1_person-or-small-group-talking",
    "7-2_person-or-small-group-shouting",
    "7-3_large-crowd",
    "7-4_amplified-speech",
    "8-1_dog-barking-whining",
]


def generate(directory: Path, sample_config: Path) -> None:
    if len(LABELS) != 31 or len(set(LABELS)) != 31:
        raise ValueError("SONYC coarse/fine taxonomy must yield 31 unique labels")
    directory.mkdir(parents=True, exist_ok=True)
    model_path = directory / "sonyc_interface_probe.onnx"
    label_path = directory / "audio_labels.txt"
    label_path.write_text("\n".join(LABELS) + "\n", encoding="utf-8")

    # Each score is computed from the maximum time-domain energy in a mel
    # band. The 31 outputs therefore change when the spectrogram changes;
    # no class label or score is injected by the GStreamer path.
    bands = np.linspace(2, 125, 31, dtype=np.int64)
    graph = helper.make_graph(
        [
            helper.make_node("ReduceMax", ["input.1"], ["mel_bands"], axes=[0, 1, 2], keepdims=0),
            helper.make_node("Gather", ["mel_bands", "bands"], ["selected"], axis=0),
            helper.make_node("Mul", ["selected", "scale"], ["scaled"]),
            helper.make_node("Add", ["scaled", "bias"], ["biased"]),
            helper.make_node("Sigmoid", ["biased"], ["output1"]),
        ],
        "sonyc-interface-spectral-probe",
        [helper.make_tensor_value_info("input.1", TensorProto.FLOAT, [1, 1, 635, 128])],
        [helper.make_tensor_value_info("output1", TensorProto.FLOAT, [31])],
        initializer=[
            numpy_helper.from_array(bands, "bands"),
            numpy_helper.from_array(np.array([0.08], np.float32), "scale"),
            numpy_helper.from_array(np.array([2.0], np.float32), "bias"),
        ],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", 13)])
    model.ir_version = 8
    onnx.checker.check_model(model)
    onnx.save(model, model_path)

    original = sample_config.read_text(encoding="utf-8")
    lines = []
    for line in original.splitlines():
        if line.startswith("onnx-file="):
            line = f"onnx-file={model_path}"
        elif line.startswith("labelfile-path="):
            line = f"labelfile-path={label_path}"
        lines.append(line)
    (directory / "config_infer_audio_sonyc.txt").write_text(
        "\n".join(lines) + "\n", encoding="utf-8"
    )
    print(model_path)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("output_dir", type=Path)
    parser.add_argument("sample_config", type=Path)
    args = parser.parse_args()
    generate(args.output_dir.resolve(), args.sample_config.resolve())
