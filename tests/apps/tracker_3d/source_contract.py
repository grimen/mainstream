#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Check the pinned unmodified SV3DT sample/configuration contract."""

import argparse
import hashlib
import json
import math
import pathlib
import re
import sys


def digest(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(pattern: str, text: str, description: str) -> None:
    if not re.search(pattern, text, re.MULTILINE):
        raise AssertionError(f"sample no longer proves {description}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", type=pathlib.Path, required=True)
    args = parser.parse_args()
    root = args.repository.resolve()
    fixture_root = root / "tests/fixtures/tracker_3d"
    manifest = json.loads((fixture_root / "manifest.json").read_text())
    sample_root = root / manifest["sample_path"]

    for relative_path, expected_hash in manifest["input_sha256"].items():
        actual = digest(sample_root / relative_path)
        if actual != expected_hash:
            raise AssertionError(f"unmodified input hash changed: {relative_path}")

    app_config = (sample_root / "configs/deepstream_app_source1_3d_tracking.txt").read_text()
    tracker_config = (sample_root / "configs/config_tracker_NvDCF_accuracy_3D.yml").read_text()
    camera_config = (sample_root / "configs/camInfo.yml").read_text()
    readme = (sample_root / "README.md").read_text()

    require(r"^uri=file://\.\./streams/Retail02_short\.mp4$", app_config, "shipped clip URI")
    require(r"^width=1920$", app_config, "1920 stream width")
    require(r"^height=1080$", app_config, "1080 stream height")
    require(r"^kitti-track-output-dir=track_results$", app_config, "track output directory")
    require(
        r"^ll-config-file=config_tracker_NvDCF_accuracy_3D\.yml$", app_config, "3D tracker config"
    )
    require(r"^\s*outputTerminatedTracks:\s*1\b", tracker_config, "terminated track dump")
    require(r"^\s*terminatedTrackFilename:\s*track_dump_\b", tracker_config, "track dump prefix")
    require(r"^\s*stateEstimatorType:\s*3\b", tracker_config, "3D state estimator")
    require(r"^\s*outputFootLocation:\s*1\b", tracker_config, "foot-location output")
    require(r"^\s*outputConvexHull:\s*0\b", tracker_config, "pinned convex-hull blocker")
    require(r"^\s*poseEstimatorType:\s*1\b", tracker_config, "pose estimator")
    require(
        r"^\s*-\s+.*/deepstream-tracker-3d/configs/camInfo\.yml$", tracker_config, "camera model"
    )
    require(r"ConvexHull Points Relative to bbox center", readme, "documented convex-hull dump")
    require(r"Foot World Position X", readme, "documented world-foot coordinates")

    matrix_match = re.search(
        r"projectionMatrix_3x4:\s*((?:\n\s*-\s*[-+0-9.eE]+){12})", camera_config
    )
    if not matrix_match:
        raise AssertionError("camera calibration does not contain a 3x4 projection matrix")
    matrix = [float(value) for value in re.findall(r"-\s*([-+0-9.eE]+)", matrix_match.group(1))]
    if len(matrix) != 12 or not all(math.isfinite(value) for value in matrix):
        raise AssertionError("camera projection matrix must contain 12 finite values")
    require(r"^\s*height:\s*205\b", camera_config, "human model height")
    require(r"^\s*radius:\s*33\b", camera_config, "human model radius")
    print("BLOCKED: inputs match, but the pinned config disables convex-hull metadata")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, KeyError, OSError, ValueError, json.JSONDecodeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
