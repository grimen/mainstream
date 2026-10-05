#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Verify the pinned contradictions blocking unmodified AMD acceptance."""

import argparse
import hashlib
import json
import pathlib
import re
import sys


def digest(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(pattern: str, text: str, description: str) -> None:
    if not re.search(pattern, text, re.MULTILINE):
        raise AssertionError(f"blocker is stale or absent: {description}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", type=pathlib.Path, required=True)
    args = parser.parse_args()
    root = args.repository.resolve()
    fixture_root = root / "tests/fixtures/issue_467"
    manifest = json.loads((fixture_root / "manifest.json").read_text())
    blockers = json.loads((fixture_root / "acceptance-blockers.json").read_text())
    sample_root = root / manifest["sample_path"]
    tracker_path = sample_root / "configs/config_tracker_NvDCF_accuracy_3D.yml"
    app_path = sample_root / "configs/deepstream_app_source1_3d_tracking.txt"
    tracker = tracker_path.read_text()
    app = app_path.read_text()

    if blockers["status"] != "resolved" or blockers["blockers"]:
        raise AssertionError("AMD mapping must be recorded as resolved with an empty blocker list")
    patch_rel = blockers["mapping"]["patch"]
    patch_path = root / patch_rel
    patch_text = patch_path.read_text()
    if "mainstream change (#467)" not in patch_text or "outputConvexHull" not in patch_text:
        raise AssertionError("mapping patch does not enable convex hull without editing the YAML")
    if "MAINSTREAM_SAMPLE_ROOT" not in patch_text:
        raise AssertionError("mapping patch does not rewrite the pinned NVIDIA absolute paths")
    if "not CUDA/VPI" not in patch_text and "not CUDA or VPI" not in patch_text:
        raise AssertionError("mapping patch does not keep the CUDA/VPI keys on the open path")
    if (
        digest(tracker_path)
        != manifest["input_sha256"]["configs/config_tracker_NvDCF_accuracy_3D.yml"]
    ):
        raise AssertionError("tracker config changed since blocker evidence was pinned")
    if (
        digest(app_path)
        != manifest["input_sha256"]["configs/deepstream_app_source1_3d_tracking.txt"]
    ):
        raise AssertionError("app config changed since blocker evidence was pinned")

    require(r"^\s*outputConvexHull:\s*0\b", tracker, "convex-hull metadata is disabled")
    require(r"^\s*visualTrackerType:\s*2\b", tracker, "NvDCF_VPI is selected")
    require(r"^\s*vpiBackend4DcfTracker:\s*1\b", tracker, "VPI CUDA backend is selected")
    if len(re.findall(r"^\s*useVPICropScaler:\s*1\b", tracker, re.MULTILINE)) < 2:
        raise AssertionError("blocker is stale: VPI crop scaling is no longer selected twice")
    require(
        r"^\s*-\s+/opt/nvidia/.*/deepstream-tracker-3d/configs/camInfo\.yml$",
        tracker,
        "absolute NVIDIA camera path",
    )
    require(r'^\s*tltEncodedModel:\s*"/opt/nvidia/', tracker, "absolute NVIDIA ReID model")
    require(r'^\s*onnxFile:\s*"/opt/nvidia/', tracker, "absolute NVIDIA pose model")
    if len(re.findall(r'^\s*modelEngineFile:\s*"/opt/nvidia/', tracker, re.MULTILINE)) < 2:
        raise AssertionError("blocker is stale: absolute NVIDIA model engines are no longer pinned")
    require(
        r"^ll-lib-file=/opt/nvidia/.*libnvds_nvmultiobjecttracker\.so$",
        app,
        "absolute tracker library",
    )
    if blockers["observer"]["status"] != "available":
        raise AssertionError("trusted EOS observer is not recorded as available")

    print(
        "PASS: pinned configs keep convex hull off and the NVIDIA/CUDA paths; "
        "AMD mapping is the open tracker"
    )
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, KeyError, OSError, ValueError, json.JSONDecodeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
