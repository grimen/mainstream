#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 mainstream contributors
"""Independent decoded-frame oracle for custom tile evidence."""

import argparse
import hashlib
import json
import pathlib
import sys


def sha256(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def is_sha256(value: object) -> bool:
    return (
        isinstance(value, str)
        and len(value) == 64
        and all(character in "0123456789abcdef" for character in value)
    )


def read_ppm(path: pathlib.Path) -> tuple[int, int, bytes]:
    data = path.read_bytes()
    if not data.startswith(b"P6\n"):
        raise AssertionError("decoded frame must be binary PPM (P6)")
    header, pixels = data.split(b"\n255\n", 1)
    parts = header.split()
    if len(parts) != 3:
        raise AssertionError("unsupported PPM header")
    width, height = int(parts[1]), int(parts[2])
    if len(pixels) != width * height * 3:
        raise AssertionError("decoded frame byte count does not match dimensions")
    return width, height, pixels


def pixel(pixels: bytes, width: int, x: int, y: int) -> tuple[int, int, int]:
    offset = (y * width + x) * 3
    return tuple(pixels[offset : offset + 3])


def check_color(
    actual: tuple[int, int, int], expected: list[int], tolerance: int, label: str
) -> None:
    if any(abs(value - target) > tolerance for value, target in zip(actual, expected)):
        raise AssertionError(f"{label}: expected {expected} +/- {tolerance}, got {actual}")


def verify(
    repository: pathlib.Path, evidence_path: pathlib.Path, frame_path: pathlib.Path, hardware: bool
) -> None:
    fixture_root = repository / "tests/fixtures/custom_tile"
    manifest = json.loads((fixture_root / "manifest.json").read_text())
    model = json.loads((fixture_root / "layout-model.json").read_text())
    evidence = json.loads(evidence_path.read_text())
    width, height, pixels = read_ppm(frame_path)

    if [width, height] != model["canvas"]:
        raise AssertionError(f"output dimensions must be {model['canvas']}, got {[width, height]}")
    if evidence.get("eos") is not True:
        raise AssertionError("app did not record EOS")
    if evidence.get("app_source_sha256") != manifest["sample"]["source_sha256"]:
        raise AssertionError("evidence does not identify the tested unchanged app source")
    if evidence.get("fixture_manifest_sha256") != sha256(fixture_root / "manifest.json"):
        raise AssertionError("evidence fixture-manifest hash mismatch")
    if evidence.get("layout_model_sha256") != sha256(fixture_root / "layout-model.json"):
        raise AssertionError("evidence layout-model hash mismatch")

    tolerance = model["rgb_tolerance"]
    for probe in model["probes"]:
        check_color(
            pixel(pixels, width, probe["point"][0], probe["point"][1]),
            probe["rgb"],
            tolerance,
            probe["name"],
        )

    if model["background"]["area_pixels"] != 0 or model["background"]["probes"]:
        for probe in model["background"]["probes"]:
            check_color(
                pixel(pixels, width, probe[0], probe[1]),
                model["background"]["rgb"],
                tolerance,
                "background",
            )

    if hardware:
        if model["background"]["area_pixels"] == 0:
            raise AssertionError(
                "hardware acceptance blocked: unchanged app exposes no outside-rectangle background pixels"
            )
        runtime = evidence.get("runtime", {})
        required = (
            "device_identity",
            "plugin_identity",
            "caps",
            "memory_type",
            "exact_command",
            "output_media_sha256",
        )
        missing = [field for field in required if not runtime.get(field)]
        if missing:
            raise AssertionError("hardware evidence missing: " + ", ".join(missing))
        expected_inputs = [source["ppm_sha256"] for source in manifest["sources"]]
        if runtime.get("fixture_source_sha256") != expected_inputs:
            raise AssertionError("hardware evidence input fixture hashes mismatch")
        media_hashes = runtime.get("input_media_sha256")
        if not isinstance(media_hashes, list) or len(media_hashes) != len(expected_inputs):
            raise AssertionError("hardware evidence must record one input media hash per source")
        if not all(is_sha256(value) for value in media_hashes):
            raise AssertionError("hardware evidence contains an invalid input media hash")
        if not is_sha256(runtime["output_media_sha256"]):
            raise AssertionError("hardware evidence contains an invalid output media hash")
        if evidence.get("decoded_frame_sha256") != sha256(frame_path):
            raise AssertionError("hardware evidence decoded-frame hash mismatch")
        if evidence.get("synthetic") is not False:
            raise AssertionError("hardware acceptance rejects synthetic evidence")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", type=pathlib.Path, required=True)
    parser.add_argument("--evidence", type=pathlib.Path, required=True)
    parser.add_argument("--frame", type=pathlib.Path, required=True)
    parser.add_argument("--hardware", action="store_true")
    args = parser.parse_args()
    try:
        verify(args.repository.resolve(), args.evidence, args.frame, args.hardware)
    except (AssertionError, KeyError, OSError, ValueError, json.JSONDecodeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    print("PASS: decoded frame follows the recorded non-grid custom layout and reached EOS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
