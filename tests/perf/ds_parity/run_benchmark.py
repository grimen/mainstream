#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
import argparse
import hashlib
import json
import os
import platform
import subprocess
from datetime import UTC, datetime
from pathlib import Path

from engine_binding import require as require_engine_bindings
from environment import collect_environment, compiled_cache

CELLS = ("n1_b1_tracker0", "n4_b4_tracker0", "n8_b8_tracker0", "n4_b4_tracker1", "n16_b16_tracker0")
HARNESS = Path(__file__).resolve().parent
COPY_CONTROLS = ("HSA_ENABLE_SDMA", "HSA_ENABLE_PEER_SDMA", "HIP_HOST_COHERENT")
# GPU_MAX_HW_QUEUES is recorded, never set: with HIP's default of four
# hardware queues per process, extra streams share queues and lose overlap.
PERFORMANCE_CONTROLS = (
    "GPU_MAX_HW_QUEUES",
    "MAINSTREAM_MIGRAPHX_GRAPH",
    "MAINSTREAM_NVINFER_OVERLAP",
    "MAINSTREAM_NVINFER_TIMING",
    *COPY_CONTROLS,
)


def runtime_controls():
    return {name: os.environ.get(name) for name in PERFORMANCE_CONTROLS}


def harness_artifacts():
    return {
        path.name: sha256(path)
        for path in sorted(HARNESS.iterdir())
        if path.is_file() and path.suffix in (".py", ".sh", ".c", ".h")
    }


def sha256(path):
    file = Path(path)
    if not file.is_file():
        return None
    digest = hashlib.sha256()
    with file.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def git_revision(repo):
    if not repo:
        return None
    try:
        toplevel = subprocess.check_output(
            ["git", "-C", str(repo), "rev-parse", "--show-toplevel"],
            text=True,
            stderr=subprocess.DEVNULL,
        ).strip()
        if Path(toplevel).resolve() != Path(repo).resolve():
            return None
        return subprocess.check_output(
            ["git", "-C", str(repo), "rev-parse", "HEAD"], text=True, stderr=subprocess.DEVNULL
        ).strip()
    except (OSError, subprocess.CalledProcessError):
        return None


def build_artifacts(app):
    if not app:
        return {}
    plugins = app.resolve().parents[2] / "gst-plugins"
    return {path.name: sha256(path) for path in sorted(plugins.glob("*.so"))}


def build_configuration(app):
    if not app:
        return {}
    cache = app.resolve().parents[2] / "CMakeCache.txt"
    if not cache.is_file():
        return {}
    settings = {}
    for line in cache.read_text().splitlines():
        if not line or line.startswith(("#", "//")) or "=" not in line:
            continue
        key, value = line.split("=", 1)
        key = key.split(":", 1)[0]
        if (
            key == "CMAKE_BUILD_TYPE"
            or key
            in (
                "CMAKE_C_COMPILER",
                "CMAKE_CXX_COMPILER",
                "CMAKE_HIP_COMPILER",
            )
            or key.startswith(("CMAKE_C_FLAGS", "CMAKE_CXX_FLAGS", "CMAKE_HIP_FLAGS"))
        ):
            settings[key] = value
    return {"cache_sha256": sha256(cache), "settings": settings}


def source_artifacts(repo):
    if not repo:
        return {}
    return {
        str(path.relative_to(repo)): sha256(path)
        for path in sorted((repo / "src" / "libs").rglob("*"))
        if path.is_file() and path.suffix in (".c", ".cpp", ".cu", ".h", ".hpp")
    }


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n")


def execute(command, env=None):
    started = datetime.now(UTC).isoformat()
    completed = subprocess.run(command, env=env, check=False).returncode
    return {
        "command": command,
        "started_utc": started,
        "finished_utc": datetime.now(UTC).isoformat(),
        "returncode": completed,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", required=True, choices=("amd", "nvidia"))
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--repo", type=Path)
    parser.add_argument("--app", type=Path)
    parser.add_argument("--seconds", type=int, default=300)
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--warmup-seconds", type=int, default=30)
    parser.add_argument("--cells", default=",".join(CELLS))
    parser.add_argument("--model", default="yolo11n.onnx")
    parser.add_argument("--generate", action="store_true")
    args = parser.parse_args()
    if args.runtime == "amd" and (not args.repo or not args.app):
        parser.error("--repo and --app are required for AMD")
    if args.seconds < 1 or args.runs != 3 or args.warmup_seconds < 0:
        parser.error("--seconds must be positive and --runs must be exactly three")
    root = args.root.resolve()
    cells = tuple(args.cells.split(","))
    if len(set(cells)) != len(cells):
        parser.error("duplicate cells are not allowed")
    unknown = set(cells) - set(CELLS)
    if unknown:
        parser.error(f"unknown cells: {sorted(unknown)}")
    if args.generate:
        command = [
            "python3",
            str(HARNESS / "generate_configs.py"),
            args.runtime,
            str(root),
            "--path-root",
            str(root) if args.runtime == "amd" else "/benchmark",
            "--model",
            args.model,
        ]
        result = execute(command)
        if result["returncode"]:
            raise SystemExit(result["returncode"])
    manifest = {
        "schema": 1,
        "runtime": args.runtime,
        "model": args.model,
        "precision_requested": "fp16",
        "measured_seconds": args.seconds,
        "warmup_seconds": args.warmup_seconds,
        "required_valid_runs": 3,
        "started_utc": datetime.now(UTC).isoformat(),
        "environment": {
            "platform": platform.platform(),
            "python": platform.python_version(),
            "repo_revision": git_revision(args.repo),
            "app_sha256": sha256(args.app) if args.app else None,
            "plugin_sha256": build_artifacts(args.app),
            "build_configuration": build_configuration(args.app),
            "source_sha256": source_artifacts(args.repo),
            "harness_revision": git_revision(HARNESS.parents[2]),
            "harness_sha256": harness_artifacts(),
            "performance_controls": runtime_controls(),
            **collect_environment(root, args.runtime, args.model),
        },
        "cells": [],
    }
    bindings = (
        require_engine_bindings(root, args.model, manifest["environment"]["model_sha256"], cells)
        if args.runtime == "nvidia"
        else {}
    )
    failed = False
    for cell in cells:
        cell_root = root / args.runtime / cell
        cell_root.mkdir(parents=True, exist_ok=True)
        sources = int(cell.split("_")[0][1:])
        cell_entry = {
            "cell": cell,
            "sources": sources,
            "warmup": None,
            "runs": [],
            "engine_sha256": sha256(
                cell_root / ("model.mxr" if args.runtime == "amd" else "model.engine")
            ),
        }
        if args.runtime == "nvidia":
            cell_entry["engine_binding"] = bindings[cell]
        if args.warmup_seconds:
            if args.runtime == "amd":
                command = [
                    str(HARNESS / "amd_cell.sh"),
                    str(root),
                    str(args.repo.resolve()),
                    str(args.app.resolve()),
                    cell,
                    str(args.warmup_seconds),
                    "0",
                ]
            else:
                command = [
                    str(HARNESS / "nvidia_cell.sh"),
                    str(root),
                    cell,
                    str(args.warmup_seconds),
                    "0",
                ]
            warmup = execute(command, os.environ.copy())
            warmup_log = cell_root / "run0.log"
            warmup.update(log=str(warmup_log), log_sha256=sha256(warmup_log))
            cell_entry["warmup"] = warmup
            cell_entry["engine_sha256"] = sha256(
                cell_root / ("model.mxr" if args.runtime == "amd" else "model.engine")
            )
            if warmup["returncode"]:
                failed = True
        for run in range(1, args.runs + 1):
            if args.runtime == "amd":
                command = [
                    str(HARNESS / "amd_cell.sh"),
                    str(root),
                    str(args.repo.resolve()),
                    str(args.app.resolve()),
                    cell,
                    str(args.seconds),
                    str(run),
                ]
            else:
                command = [
                    str(HARNESS / "nvidia_cell.sh"),
                    str(root),
                    cell,
                    str(args.seconds),
                    str(run),
                ]
            result = execute(command, os.environ.copy())
            log = cell_root / f"run{run}.log"
            result.update(
                log=str(log),
                log_sha256=sha256(log),
                app_config_sha256=sha256(cell_root / "app.txt"),
                pgie_config_sha256=sha256(cell_root / "pgie.txt"),
                engine_sha256=sha256(
                    cell_root / ("model.mxr" if args.runtime == "amd" else "model.engine")
                ),
            )
            if args.runtime == "amd":
                result["model_engine_kind"] = "onnx_marker"
                result["compiled_cache"] = compiled_cache(root)
            write_json(cell_root / f"run{run}.manifest.json", result)
            cell_entry["runs"].append(result)
            if result["returncode"]:
                failed = True
        manifest["cells"].append(cell_entry)
        write_json(root / args.runtime / "manifest.json", manifest)
    manifest["finished_utc"] = datetime.now(UTC).isoformat()
    write_json(root / args.runtime / "manifest.json", manifest)
    print(root / args.runtime / "manifest.json")
    raise SystemExit(1 if failed else 0)


if __name__ == "__main__":
    main()
