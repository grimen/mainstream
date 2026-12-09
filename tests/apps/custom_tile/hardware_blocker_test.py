#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Prove otherwise-complete hardware evidence cannot waive background pixels."""

import argparse
import hashlib
import json
import pathlib
import sys

from cpu_oracle_test import custom_pixels, ppm
from oracle import verify


def digest(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", type=pathlib.Path, required=True)
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    args = parser.parse_args()
    root = args.repository.resolve()
    fixture_root = root / "tests/fixtures/custom_tile"
    manifest = json.loads((fixture_root / "manifest.json").read_text())
    model = json.loads((fixture_root / "layout-model.json").read_text())
    colors = [entry["rgb"] for entry in manifest["sources"]]
    args.output_dir.mkdir(parents=True, exist_ok=True)
    frame = args.output_dir / "decoded.ppm"
    evidence = args.output_dir / "evidence.json"
    width, height = model["canvas"]
    frame.write_bytes(ppm(width, height, custom_pixels(width, height, colors)))
    evidence.write_text(
        json.dumps(
            {
                "synthetic": False,
                "eos": True,
                "app_source_sha256": manifest["sample"]["source_sha256"],
                "fixture_manifest_sha256": digest(fixture_root / "manifest.json"),
                "layout_model_sha256": digest(fixture_root / "layout-model.json"),
                "decoded_frame_sha256": digest(frame),
                "runtime": {
                    "device_identity": "contract-fixture",
                    "plugin_identity": "contract-fixture",
                    "caps": "video/x-raw,format=RGB,width=1280,height=720",
                    "memory_type": "contract-fixture",
                    "exact_command": "contract-fixture",
                    "fixture_source_sha256": [
                        source["ppm_sha256"] for source in manifest["sources"]
                    ],
                    "input_media_sha256": ["0" * 64 for _ in manifest["sources"]],
                    "output_media_sha256": "1" * 64,
                },
            },
            sort_keys=True,
            indent=2,
        )
        + "\n"
    )
    try:
        verify(root, evidence, frame, hardware=True)
    except AssertionError as error:
        if "no outside-rectangle background pixels" not in str(error):
            raise
        print(f"PASS: {error}")
        return 0
    raise AssertionError("hardware acceptance waived the background requirement")


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, KeyError, OSError, ValueError, json.JSONDecodeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
