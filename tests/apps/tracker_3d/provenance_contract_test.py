#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Mutation tests for path-bound identities, exact command, and freshness."""

import argparse
import copy
import json
import os
import pathlib
import sys
import time
import uuid

from provenance import snapshot, verify_provenance


def write(path: pathlib.Path, value: str) -> pathlib.Path:
    path.write_text(value)
    return path


def expect_reject(
    name: str,
    provenance: dict[str, object],
    identities: dict[str, pathlib.Path],
    argv: list[str],
    cwd: pathlib.Path,
    track_dump: pathlib.Path,
) -> None:
    try:
        verify_provenance(provenance, identities, argv, cwd, track_dump)
    except AssertionError as error:
        print(f"PASS: {name} rejected: {error}")
        return
    raise AssertionError(f"mutation unexpectedly accepted: {name}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    args = parser.parse_args()
    args.output_dir.mkdir(parents=True, exist_ok=True)
    config_dir = args.output_dir / "configs"
    config_dir.mkdir(exist_ok=True)
    app = write(args.output_dir / "deepstream-app", "app-v1")
    observer = write(args.output_dir / "trusted-observer", "observer-v1")
    config = write(config_dir / "deepstream_app_source1_3d_tracking.txt", "config-v1")
    tracker = write(config_dir / "config_tracker_NvDCF_accuracy_3D.yml", "tracker-v1")
    model = write(args.output_dir / "peoplenet.onnx", "model-v1")
    plugin = write(args.output_dir / "libnvds_nvmultiobjecttracker.so", "plugin-v1")
    track_dump = write(args.output_dir / "track_dump_0.txt", "track-v1")
    identities = {
        "app_binary": app,
        "observer": observer,
        "sample:app_config": config,
        "sample:tracker_config": tracker,
        "model:peoplenet_onnx": model,
        "plugin:tracker_library": plugin,
    }
    argv = [str(app.resolve()), "-c", str(config.resolve())]
    track_mtime = track_dump.stat().st_mtime_ns
    provenance = {
        "schema": "tracker-3d-observer-v1",
        "run_id": str(uuid.uuid4()),
        "start_time_ns": track_mtime - 1_000_000,
        "end_time_ns": track_mtime + 1_000_000,
        "exit_code": 0,
        "eos_observed": True,
        "device_identity": {
            "vendor": "contract-vendor",
            "device": "contract-device",
            "driver": "contract-driver",
            "bus": "contract-bus",
        },
        "caps": "video/x-raw,width=1920,height=1080",
        "memory_type": "contract-memory",
        "argv": argv,
        "cwd": str(config_dir.resolve()),
        "identities": {label: snapshot(path) for label, path in identities.items()},
        "track_dump": snapshot(track_dump),
    }
    verify_provenance(provenance, identities, argv, config_dir, track_dump)

    for label, mutation_name in (
        ("app_binary", "fake app hash"),
        ("model:peoplenet_onnx", "fake model hash"),
        ("plugin:tracker_library", "fake plugin hash"),
        ("sample:tracker_config", "fake config hash"),
    ):
        mutated = copy.deepcopy(provenance)
        mutated["identities"][label]["sha256"] = "0" * 64
        expect_reject(mutation_name, mutated, identities, argv, config_dir, track_dump)

    wrong_command = copy.deepcopy(provenance)
    wrong_command["argv"] = [str(app.resolve()), "-c", "other-config.txt"]
    expect_reject("mismatched command", wrong_command, identities, argv, config_dir, track_dump)

    stale = copy.deepcopy(provenance)
    stale["start_time_ns"] = track_mtime + 1
    stale["end_time_ns"] = track_mtime + 2_000_000
    expect_reject("stale track dump", stale, identities, argv, config_dir, track_dump)

    model.write_text("model-v2")
    now_ns = time.time_ns()
    os.utime(model, ns=(now_ns, now_ns))
    expect_reject("mutated model file", provenance, identities, argv, config_dir, track_dump)
    print("PASS: path-bound provenance accepts baseline and rejects all mutations")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, KeyError, OSError, ValueError, json.JSONDecodeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
