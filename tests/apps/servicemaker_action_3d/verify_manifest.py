#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""CPU-only provenance and independent open-config check."""

from __future__ import annotations

import hashlib
import json
import subprocess
import sys
from pathlib import Path


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> None:
    root = Path(sys.argv[1])
    manifest = json.loads((root / "tests/fixtures/servicemaker_action_3d/manifest.json").read_text())
    for item in manifest["source"].values():
        assert digest(root / item["path"]) == item["sha256"], item["path"]
    # The acceptance runs refuse a sequence-preprocess source that drifted
    # from its reviewed pin; catch that drift here, on any host.
    provenance = manifest["open_sequence_provenance"]
    sequence_source = root / provenance["source_path"]
    assert digest(sequence_source) == provenance["source_sha256"], provenance["source_path"]
    fixture = manifest["fixture"]
    media = root / "tests/fixtures/servicemaker_action_3d" / fixture["path"]
    assert digest(media) == fixture["sha256"]
    probe = json.loads(
        subprocess.check_output(
            [
                "ffprobe",
                "-v",
                "error",
                "-select_streams",
                "v:0",
                "-show_entries",
                "stream=codec_name,width,height,nb_frames,r_frame_rate",
                "-of",
                "json",
                str(media),
            ],
            text=True,
        )
    )["streams"][0]
    assert [
        probe["codec_name"],
        probe["width"],
        probe["height"],
        int(probe["nb_frames"]),
        probe["r_frame_rate"],
    ] == [
        fixture["codec"],
        fixture["width"],
        fixture["height"],
        fixture["frames"],
        fixture["frame_rate"],
    ]
    preprocess = (root / manifest["source"]["preprocess_config"]["path"]).read_text()
    infer = (root / manifest["source"]["infer_config"]["path"]).read_text()
    labels = (root / manifest["source"]["labels"]["path"]).read_text().strip().split(";")
    assert "network-input-shape= 4;3;32;224;224" in preprocess
    assert "input-tensor-from-meta=1" in infer
    assert manifest["oracle"]["tensor_shape"] == [4, 3, 32, 224, 224]
    assert manifest["oracle"]["expected_label"] in labels
    assert fixture["frames"] > manifest["oracle"]["tensor_shape"][2]
    print("Service Maker 3D action source, temporal config, and fixture manifest passed")


if __name__ == "__main__":
    main()
