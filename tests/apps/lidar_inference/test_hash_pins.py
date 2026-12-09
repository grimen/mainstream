#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Preflight must reject absent and mismatched acceptance input pins."""

from __future__ import annotations

import hashlib
import tempfile
from pathlib import Path

from run_acceptance import verify_pins


def fails(manifest: dict, files: dict[str, Path]) -> bool:
    try:
        verify_pins(manifest, files)
    except RuntimeError:
        return True
    return False


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="lidar_inference-pin-test-") as temporary:
        sample = Path(temporary) / "sample"
        sample.write_bytes(b"contract fixture")
        files = {
            name: sample
            for name in ("config", "data_list", "102.bin", "103.bin", "pointpillars.onnx")
        }
        digest = hashlib.sha256(sample.read_bytes()).hexdigest()
        pins = {name: digest for name in files}
        manifest = {"acceptance_sha256": pins}
        assert verify_pins(manifest, files) == pins
        manifest["acceptance_sha256"]["pointpillars.onnx"] = None
        assert fails(manifest, files), "missing model pin was accepted"
        manifest["acceptance_sha256"]["pointpillars.onnx"] = "0" * 64
        assert fails(manifest, files), "mismatched model pin was accepted"
    print("Lidar inference acceptance hash-pin preflight passed")


if __name__ == "__main__":
    main()
