#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Exercise acceptance and required failure boundaries with pinned fixtures."""

import argparse
import hashlib
import json
import pathlib
import sys

from track_dump_oracle import verify


def digest(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", type=pathlib.Path, required=True)
    parser.add_argument(
        "--case",
        choices=("accept", "reject-2d", "reject-ephemeral", "reject-nonfinite"),
        required=True,
    )
    args = parser.parse_args()
    fixture_root = args.repository.resolve() / "tests/fixtures/tracker_3d"
    manifest = json.loads((fixture_root / "manifest.json").read_text())
    fixture_name = manifest["oracle_fixtures"][args.case]
    fixture_path = fixture_root / fixture_name
    if digest(fixture_path) != manifest["oracle_fixture_sha256"][fixture_name]:
        raise AssertionError(f"fixture hash mismatch: {fixture_name}")
    should_accept = args.case == "accept"
    try:
        verify(
            fixture_path,
            manifest["oracle"]["minimum_track_frames"],
            manifest["oracle"]["minimum_convex_hull_points"],
        )
    except AssertionError as error:
        if should_accept:
            raise
        print(f"PASS: {args.case} fixture rejected: {error}")
        return 0
    if not should_accept:
        raise AssertionError(f"{args.case} fixture unexpectedly satisfied the 3D contract")
    print("PASS: independent 3D track fixture accepted")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, KeyError, OSError, ValueError, json.JSONDecodeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
