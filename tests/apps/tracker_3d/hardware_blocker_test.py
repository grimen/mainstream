#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Prove a hand-authored trace/provenance pair cannot pass while blocked."""

import argparse
import json
import os
import pathlib
import subprocess
import sys


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", type=pathlib.Path, required=True)
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    args = parser.parse_args()
    args.output_dir.mkdir(parents=True, exist_ok=True)
    sample_root = args.output_dir / "sample"
    sample_root.mkdir(exist_ok=True)
    app = args.output_dir / "deepstream-app"
    observer = args.output_dir / "observer"
    track_dump = args.output_dir / "track_dump_0.txt"
    provenance = args.output_dir / "provenance.json"
    app.write_text("hand-authored-app")
    observer.write_text("hand-authored-observer")
    track_dump.write_text("1,42,100,120,80,180,0.95,-1,1,-1,0,2,0.8,140,300,-1|-1|1|-1|0|1\n")
    provenance.write_text(json.dumps({"eos_observed": True}) + "\n")
    command = [
        sys.executable,
        str(args.repository / "tests/apps/tracker_3d/acceptance.py"),
        "--repository",
        str(args.repository),
        "--provenance",
        str(provenance),
        "--track-dump",
        str(track_dump),
        "--sample-root",
        str(sample_root),
        "--app-binary",
        str(app),
        "--observer",
        str(observer),
    ]
    environment = os.environ.copy()
    environment["TRACKER_3D_ENABLE_HARDWARE"] = "1"
    result = subprocess.run(command, check=False, capture_output=True, text=True, env=environment)
    if result.returncode == 0 or "PASS:" in result.stdout:
        raise AssertionError("hand-authored trace/provenance pair was accepted")
    if "FAIL:" not in result.stderr:
        raise AssertionError(f"acceptance failed for the wrong reason: {result.stderr.strip()}")
    print("PASS: hand-authored trace/provenance pair rejected")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, OSError, ValueError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
