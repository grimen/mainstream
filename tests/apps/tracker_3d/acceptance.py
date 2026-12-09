#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Fail-closed verifier for externally captured tracker 3D hardware evidence."""

import argparse
import json
import os
import pathlib
import sys

from provenance import map_closed, snapshot, verify_provenance
from track_dump_oracle import verify


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", type=pathlib.Path, required=True)
    parser.add_argument("--provenance", type=pathlib.Path)
    parser.add_argument("--track-dump", type=pathlib.Path)
    parser.add_argument("--sample-root", type=pathlib.Path)
    parser.add_argument("--app-binary", type=pathlib.Path)
    parser.add_argument("--observer", type=pathlib.Path)
    args = parser.parse_args()

    if os.environ.get("TRACKER_3D_ENABLE_HARDWARE") != "1":
        print("SKIP: tracker 3D AMD/model acceptance requires TRACKER_3D_ENABLE_HARDWARE=1")
        return 77
    required_args = (
        args.provenance,
        args.track_dump,
        args.sample_root,
        args.app_binary,
        args.observer,
    )
    if any(value is None for value in required_args):
        print(
            "FAIL: hardware opt-in requires provenance, track dump, sample root, app binary, and observer",
            file=sys.stderr,
        )
        return 2

    root = args.repository.resolve()
    fixture_root = root / "tests/fixtures/tracker_3d"
    try:
        manifest = json.loads((fixture_root / "manifest.json").read_text())
        blockers = json.loads((fixture_root / "acceptance-blockers.json").read_text())
        if blockers["status"] != "resolved" or blockers["blockers"]:
            raise AssertionError(
                "unmodified AMD acceptance is owner-blocked; see acceptance-blockers.json"
            )
        if blockers["observer"]["status"] != "available":
            raise AssertionError("trusted fresh-run EOS observer is unavailable")

        sample_root = args.sample_root.resolve(strict=True)
        app_config = sample_root / "configs/deepstream_app_source1_3d_tracking.txt"
        identities = {
            "app_binary": args.app_binary,
            "observer": args.observer,
        }
        for relative_path in manifest["input_sha256"]:
            identities[f"sample:{relative_path}"] = sample_root / relative_path
        config_dir = app_config.parent
        for key, configured_path in manifest["required_models"].items():
            model_path = pathlib.Path(configured_path)
            identities[f"model:{key}"] = map_closed(
                model_path if model_path.is_absolute() else config_dir / model_path
            )
        identities["plugin:tracker_library"] = map_closed(
            pathlib.Path(manifest["runtime_paths"]["tracker_library"])
        )
        identities["camera:configured_calibration"] = map_closed(
            pathlib.Path(manifest["runtime_paths"]["camera_calibration"])
        )
        for relative_path, expected_hash in manifest["input_sha256"].items():
            actual = snapshot(sample_root / relative_path)
            if actual["sha256"] != expected_hash:
                raise AssertionError(f"unmodified sample input mismatch: {relative_path}")
        provenance = json.loads(args.provenance.read_text())
        expected_argv = [
            str(args.app_binary.resolve(strict=True)),
            "-c",
            str(app_config.resolve(strict=True)),
        ]
        verify_provenance(provenance, identities, expected_argv, config_dir, args.track_dump)
        verify(
            args.track_dump,
            manifest["oracle"]["minimum_track_frames"],
            manifest["oracle"]["minimum_convex_hull_points"],
        )
    except (AssertionError, KeyError, OSError, ValueError, json.JSONDecodeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    print("PASS: hardware evidence records EOS and persistent finite SV3DT output")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
