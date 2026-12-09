#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 mainstream contributors
"""Build deterministic CPU frames and prove both sides of the oracle."""

import argparse
import hashlib
import json
import pathlib
import sys

from oracle import verify


def ppm(width: int, height: int, pixels: bytes) -> bytes:
    return f"P6\n{width} {height}\n255\n".encode() + pixels


def custom_pixels(width: int, height: int, colors: list[list[int]]) -> bytes:
    data = bytearray(width * height * 3)
    split_x = int(width * 0.66)
    split_y = int(height * 0.50)
    for y in range(height):
        for x in range(width):
            source = 0 if x < split_x else (1 if y < split_y else 2)
            offset = (y * width + x) * 3
            data[offset : offset + 3] = bytes(colors[source])
    return bytes(data)


def grid_pixels(width: int, height: int, colors: list[list[int]]) -> bytes:
    data = bytearray(width * height * 3)
    for y in range(height):
        for x in range(width):
            source = min(2, (x * 3) // width)
            offset = (y * width + x) * 3
            data[offset : offset + 3] = bytes(colors[source])
    return bytes(data)


def digest(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", type=pathlib.Path, required=True)
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    parser.add_argument("--expect", choices=("accept", "reject-default-grid"), required=True)
    args = parser.parse_args()
    root = args.repository.resolve()
    fixture_root = root / "tests/fixtures/custom_tile"
    manifest = json.loads((fixture_root / "manifest.json").read_text())
    model = json.loads((fixture_root / "layout-model.json").read_text())
    colors = [entry["rgb"] for entry in manifest["sources"]]
    width, height = model["canvas"]
    args.output_dir.mkdir(parents=True, exist_ok=True)
    frame = args.output_dir / "decoded.ppm"
    evidence = args.output_dir / "evidence.json"

    pixels = (
        custom_pixels(width, height, colors)
        if args.expect == "accept"
        else grid_pixels(width, height, colors)
    )
    frame.write_bytes(ppm(width, height, pixels))
    evidence.write_text(
        json.dumps(
            {
                "synthetic": True,
                "eos": True,
                "app_source_sha256": manifest["sample"]["source_sha256"],
                "fixture_manifest_sha256": digest(fixture_root / "manifest.json"),
                "layout_model_sha256": digest(fixture_root / "layout-model.json"),
            },
            sort_keys=True,
            indent=2,
        )
        + "\n"
    )

    try:
        verify(root, evidence, frame, hardware=False)
    except AssertionError as error:
        if args.expect == "reject-default-grid":
            print(f"PASS: default grid rejected: {error}")
            return 0
        raise
    if args.expect == "reject-default-grid":
        print("FAIL: oracle accepted the forbidden default grid", file=sys.stderr)
        return 1
    print("PASS: independent synthetic custom-layout frame accepted")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, KeyError, OSError, ValueError, json.JSONDecodeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
