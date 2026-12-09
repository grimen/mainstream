#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Frozen message-probe throughput and separately paced source-to-meta cohorts."""

import argparse
import configparser
import csv
import json
import math
import os
import re
import statistics
import subprocess
import time
from datetime import UTC, datetime
from pathlib import Path

from engine_binding import require as require_engine_bindings
from environment import collect_environment, compiled_cache
from resources import snapshot
from run_benchmark import (
    CELLS,
    HARNESS,
    build_artifacts,
    build_configuration,
    git_revision,
    harness_artifacts,
    runtime_controls,
    sha256,
    source_artifacts,
    write_json,
)

IMAGE = "nvcr.io/nvidia/deepstream:9.1-triton-multiarch"


def validate_pgie(path, prefix, model, batch):
    config = configparser.ConfigParser(interpolation=None)
    try:
        config.read(path)
        properties = config["property"]
        expected = {
            "onnx-file": str(prefix / "assets" / model),
            "custom-lib-path": str(prefix / "assets/libnvdsinfer_custom_impl_Yolo.so"),
            "batch-size": str(batch),
            "network-mode": "2",
            "interval": "0",
            "gpu-id": "0",
        }
        return [key for key, value in expected.items() if properties.get(key) != value]
    except (configparser.Error, KeyError):
        return ["invalid_pgie"]


def number(value):
    return isinstance(value, (int, float)) and math.isfinite(value)


def validate_result(result, sources, seconds, fps):
    errors = []
    if result.get("status") != "complete":
        errors.append("incomplete_result")
    for key, expected in (
        ("sources", sources),
        ("measured_seconds", seconds),
        ("offered_fps_per_source", fps),
        ("pending_frames", 0),
        ("identity_errors", 0),
        ("invalid_metadata", 0),
    ):
        if result.get(key) != expected:
            errors.append(key)
    for key in ("measured_frames", "objects", "payloads", "pipeline_fps"):
        if not number(result.get(key)) or result[key] <= 0:
            errors.append(key)
    begin, end, stop = (
        result.get(key) for key in ("measurement_started_us", "measurement_ended_us", "stopped_us")
    )
    if (
        not all(number(v) for v in (begin, end, stop))
        or end - begin != seconds * 1_000_000
        or stop < end
    ):
        errors.append("clock_window")
    rates, gaps = result.get("source_rates", []), result.get("source_max_gap_ms", [])
    if len(rates) != sources or any(
        not number(v) or v <= 0 or (fps and v < 0.95 * fps) for v in rates
    ):
        errors.append("source_progress")
    if len(gaps) != sources or any(not number(v) or v < 0 or v > 30_000 for v in gaps):
        errors.append("source_starvation")
    for key in ("pipeline_latency_p50_us", "pipeline_latency_p99_us"):
        value = result.get(key)
        if (fps and (not number(value) or value < 0)) or (not fps and value is not None):
            errors.append(key)
    return errors


def summarize_cell(runs):
    valid = len(runs) == 3 and all(run.get("valid") for run in runs)
    result = {"valid": valid, "valid_run_count": sum(bool(r.get("valid")) for r in runs)}
    for key in (
        "pipeline_fps",
        "pipeline_latency_p50_us",
        "pipeline_latency_p99_us",
        "zero_copy_ratio",
    ):
        values = [r["result"].get(key) for r in runs if r.get("valid")]
        measured = valid and len(values) == 3 and all(number(v) for v in values)
        result[key] = statistics.median(values) if measured else None
        result[key + "_range"] = [min(values), max(values)] if measured else None
    return result


def validate_csv(path, result, fps):
    counts = [0] * result.get("sources", 0)
    delays = []
    try:
        with path.open() as stream:
            for row in csv.DictReader(stream):
                source = int(row["source"])
                if source < 0 or source >= len(counts):
                    return ["csv_source"]
                counts[source] += 1
                cohort_time = int(row["started_us"] if fps else row["ended_us"])
                if (
                    not result["measurement_started_us"]
                    <= cohort_time
                    < result["measurement_ended_us"]
                ):
                    return ["csv_cohort_window"]
                if fps:
                    delay = int(row["ended_us"]) - int(row["started_us"])
                    if delay < 0 or int(row["latency_us"]) != delay:
                        return ["csv_clock"]
                    delays.append(delay)
                elif row["started_us"] or row["latency_us"]:
                    return ["csv_unpaced_latency"]
        if sum(counts) != result.get("measured_frames"):
            return ["csv_frame_count"]
        expected = [n / result["measured_seconds"] for n in counts]
        if any(
            abs(a - b) > 0.000001 for a, b in zip(expected, result["source_rates"], strict=True)
        ):
            return ["csv_source_count"]
        if delays:
            delays.sort()
            for quantile, key in (
                (0.5, "pipeline_latency_p50_us"),
                (0.99, "pipeline_latency_p99_us"),
            ):
                if delays[math.ceil(quantile * len(delays)) - 1] != result.get(key):
                    return ["csv_percentile"]
    except (OSError, ValueError, KeyError, TypeError):
        return ["csv_invalid"]
    return []


def observe_resources(samples, result):
    start, end = result.get("measurement_started_us", 0), result.get("measurement_ended_us", 0)
    stable = [s for s in samples if s.get("alive") and start <= s["monotonic_us"] < end]
    ticks = [s["monotonic_us"] for s in stable]
    gaps = [b - a for a, b in zip(ticks, ticks[1:])]
    clock_covered = bool(ticks) and ticks[0] - start <= 1_500_000 and end - ticks[-1] <= 1_500_000
    clock_covered = clock_covered and all(0 < gap <= 2_500_000 for gap in gaps)
    output = {
        "samples": len(stable),
        "coverage_complete": clock_covered
        and len(stable) >= max(1, result.get("measured_seconds", 0) - 2),
        "max_interval_us": max(gaps) if gaps else None,
        "internal_import_event_buffer_counts": "unmeasured",
    }
    for key in ("rss_kib", "vsz_kib", "pinned_kib", "locked_kib", "fds", "threads"):
        values = [s[key] for s in stable if number(s.get(key))]
        if values:
            width = max(1, len(values) // 5)
            output[key] = {
                "min": min(values),
                "max": max(values),
                "first_quintile_median": statistics.median(values[:width]),
                "last_quintile_median": statistics.median(values[-width:]),
            }
    return output


def telemetry(runtime):
    command = (
        [
            "/opt/rocm/bin/rocm-smi",
            "--showuse",
            "--showpower",
            "--showtemp",
            "--showclocks",
            "--showmemuse",
            "--csv",
        ]
        if runtime == "amd"
        else [
            "nvidia-smi",
            "--query-gpu=timestamp,pstate,temperature.gpu,utilization.gpu,utilization.memory,utilization.decoder,memory.used,clocks.sm,clocks.mem,power.draw",
            "--format=csv,noheader,nounits",
        ]
    )
    try:
        result = subprocess.run(command, capture_output=True, text=True, timeout=5)
        return {
            "command": command,
            "returncode": result.returncode,
            "stdout": result.stdout,
            "stderr": result.stderr,
        }
    except (OSError, subprocess.TimeoutExpired) as error:
        return {"command": command, "error": str(error)}


def run_one(args, cell, fps, seconds, tag):
    root = args.root
    directory = root / args.runtime / cell
    directory.mkdir(parents=True, exist_ok=True)
    paths = {
        kind: directory / f"{tag}.{suffix}"
        for kind, suffix in (
            ("log", "log"),
            ("csv", "csv"),
            ("resources", "resources.jsonl"),
            ("telemetry", "telemetry.jsonl"),
        )
    }
    sources, batch, tracker = (
        int(cell.split("_")[0][1:]),
        int(cell.split("_")[1][1:]),
        int(cell[-1]),
    )
    prefix = root if args.runtime == "amd" else Path("/benchmark")
    arguments = [
        args.runtime,
        str(prefix / "assets/sample_1080p_h264_x8.mp4"),
        str(prefix / args.runtime / cell / "pgie.txt"),
        str(sources),
        str(batch),
        str(tracker),
        str(fps),
        str(seconds),
        str(args.discard_seconds),
        str(prefix / args.runtime / cell / paths["csv"].name),
        str(prefix / "assets/msgconv.ini"),
    ]
    cid = directory / f"{tag}.cid"
    command = [str(args.binary), *arguments]
    if args.runtime == "nvidia":
        image_id = subprocess.check_output(
            ["docker", "image", "inspect", "--format", "{{.Id}}", IMAGE], text=True
        ).strip()
        command = [
            "docker",
            "run",
            "--rm",
            "--cidfile",
            str(cid),
            "--user",
            f"{os.getuid()}:{os.getgid()}",
            "--runtime=nvidia",
            "--gpus",
            "all",
            "-v",
            str(root) + ":/benchmark",
            "-e",
            f"GST_REGISTRY=/benchmark/{args.runtime}/gst-registry.bin",
            "--entrypoint",
            "/benchmark/bin/e2e_bench",
            image_id,
            *arguments,
        ]
    assets = {
        name: sha256(root / "assets" / name)
        for name in (
            args.model,
            "sample_1080p_h264_x8.mp4",
            "libnvdsinfer_custom_impl_Yolo.so",
            "labels_coco.txt",
            "msgconv.ini",
        )
    }
    evidence = {
        "command": command,
        "started_utc": datetime.now(UTC).isoformat(),
        "assets_sha256": assets,
        "binary_sha256": sha256(args.binary),
        "pgie_sha256": sha256(directory / "pgie.txt"),
        "engine_sha256": sha256(directory / "model.engine") if args.runtime == "nvidia" else None,
        "compiled_cache": compiled_cache(root),
        "performance_controls": runtime_controls(),
    }
    samples = []
    deadline = time.monotonic() + seconds + args.discard_seconds + 90
    container_id, process_pid = None, None
    with (
        paths["log"].open("w") as log,
        paths["resources"].open("w") as resource_log,
        paths["telemetry"].open("w") as telemetry_log,
    ):
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT)
        try:
            if args.runtime == "amd":
                process_pid = process.pid
            else:
                while process.poll() is None and time.monotonic() < deadline:
                    if cid.is_file() and cid.read_text().strip():
                        container_id = cid.read_text().strip()
                        probe = subprocess.run(
                            ["docker", "inspect", "--format", "{{.State.Pid}}", container_id],
                            capture_output=True,
                            text=True,
                        )
                        if (
                            probe.returncode == 0
                            and probe.stdout.strip().isdigit()
                            and int(probe.stdout) > 0
                        ):
                            process_pid = int(probe.stdout)
                            break
                    time.sleep(0.1)
            evidence["process_pid"] = process_pid
            tick = time.monotonic()
            while process.poll() is None:
                if time.monotonic() >= deadline:
                    evidence["timeout"] = True
                    break
                sample = snapshot(process_pid) if process_pid else {"alive": False}
                sample["monotonic_us"] = int(time.monotonic() * 1e6)
                samples.append(sample)
                resource_log.write(json.dumps(sample) + "\n")
                resource_log.flush()
                value = telemetry(args.runtime)
                value["monotonic_us"] = int(time.monotonic() * 1e6)
                telemetry_log.write(json.dumps(value) + "\n")
                telemetry_log.flush()
                tick += 1
                time.sleep(max(0, tick - time.monotonic()))
        finally:
            if process.poll() is None:
                if container_id:
                    subprocess.run(
                        ["docker", "stop", "-t", "10", container_id], capture_output=True
                    )
                else:
                    process.terminate()
                try:
                    process.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
        evidence["returncode"] = process.wait()
    evidence["finished_utc"] = datetime.now(UTC).isoformat()
    text = paths["log"].read_text(errors="replace")
    rows = [line[7:] for line in text.splitlines() if line.startswith("RESULT ")]
    try:
        result = json.loads(rows[0]) if len(rows) == 1 else {}
    except json.JSONDecodeError:
        result = {}
    failures = validate_result(result, sources, seconds, fps)
    if evidence["returncode"]:
        failures.append("nonzero_exit")
    counters = [
        {key: int(value) for key, value in re.findall(r"([a-z]+)=(\d+)", line)}
        for line in text.splitlines()
        if "mainstream-migraphx-graph:" in line
    ]
    evidence["graph_counters"] = counters
    if args.runtime == "amd" and runtime_controls()["MAINSTREAM_MIGRAPHX_GRAPH"] == "1":
        if not counters or any(
            c.get("captures") != 1
            or c.get("replays", 0) <= 0
            or c.get("fallbacks")
            or c.get("disabled")
            for c in counters
        ):
            failures.append("graph_replay_not_confirmed")
    if result:
        failures.extend(validate_csv(paths["csv"], result, fps))
    if (
        sha256(args.binary) != evidence["binary_sha256"]
        or sha256(directory / "pgie.txt") != evidence["pgie_sha256"]
    ):
        failures.append("artifact_changed_during_run")
    if any(sha256(root / "assets" / name) != digest for name, digest in assets.items()):
        failures.append("asset_changed_during_run")
    cache_after = compiled_cache(root)
    engine_after = sha256(directory / "model.engine") if args.runtime == "nvidia" else None
    if not tag.endswith("warmup") and (
        cache_after != evidence["compiled_cache"] or engine_after != evidence["engine_sha256"]
    ):
        failures.append("engine_changed_during_measurement")
    resource_summary = observe_resources(samples, result)
    if result and not resource_summary["coverage_complete"]:
        failures.append("resource_sampling_incomplete")
    evidence.update(
        result=result,
        failures=failures,
        valid=not failures,
        resource_summary=resource_summary,
        compiled_cache_after=cache_after,
        engine_sha256_after=engine_after,
        files={
            key: {"path": str(path.relative_to(root)), "sha256": sha256(path)}
            for key, path in paths.items()
        },
    )
    write_json(directory / f"{tag}.json", evidence)
    print(
        cell,
        tag,
        "valid=" + str(evidence["valid"]),
        "fps=" + str(result.get("pipeline_fps")),
        failures,
        flush=True,
    )
    return evidence


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", required=True, choices=("amd", "nvidia"))
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--binary", required=True, type=Path)
    parser.add_argument("--repo", type=Path)
    parser.add_argument("--app", type=Path)
    parser.add_argument("--model", default="yolov8s.onnx")
    parser.add_argument("--seconds", default=300, type=int)
    parser.add_argument("--warmup-seconds", default=30, type=int)
    parser.add_argument("--discard-seconds", default=10, type=int)
    parser.add_argument("--cells", default=",".join(CELLS))
    parser.add_argument("--modes", default="throughput,latency")
    args = parser.parse_args()
    args.root, args.binary = args.root.resolve(), args.binary.resolve()
    cells, modes = args.cells.split(","), args.modes.split(",")
    if (
        args.seconds < 1
        or args.warmup_seconds < 1
        or args.discard_seconds < 0
        or not set(cells) <= set(CELLS)
        or len(set(cells)) != len(cells)
        or not set(modes) <= {"throughput", "latency"}
        or len(set(modes)) != len(modes)
    ):
        parser.error("invalid cells, modes or durations")
    if any(os.environ.get(name) for name in ("PARITY_E2E_NO_MSGCONV", "PARITY_E2E_TRACE")):
        parser.error("diagnostic ablations must not enter this series")
    if args.runtime == "amd" and (not args.repo or not args.app):
        parser.error("AMD requires --repo and --app provenance")
    prefix = args.root if args.runtime == "amd" else Path("/benchmark")
    for cell in cells:
        failures = validate_pgie(
            args.root / args.runtime / cell / "pgie.txt",
            prefix,
            args.model,
            int(cell.split("_")[1][1:]),
        )
        if failures:
            parser.error(f"{cell}: configuration does not match series: {failures}")
    required = (
        args.model,
        "sample_1080p_h264_x8.mp4",
        "libnvdsinfer_custom_impl_Yolo.so",
        "labels_coco.txt",
        "msgconv.ini",
    )
    if not args.binary.is_file() or any(
        not (args.root / "assets" / name).is_file() for name in required
    ):
        parser.error("binary and every pinned input asset are required")
    runtime_root = args.root / args.runtime
    manifest_path = runtime_root / "e2e-manifest.json"
    if manifest_path.exists():
        parser.error("manifest exists; choose an isolated root")
    manifest = {
        "schema": 1,
        "series": "msgconv-probe-v1",
        "runtime": args.runtime,
        "model": args.model,
        "measured_seconds": args.seconds,
        "discard_seconds": args.discard_seconds,
        "warmup_seconds": args.warmup_seconds,
        "required_runs": 3,
        "cells": [],
        "started_utc": datetime.now(UTC).isoformat(),
        "environment": {
            "repo_revision": git_revision(args.repo),
            "harness_revision": git_revision(HARNESS.parents[2]),
            "harness_sha256": harness_artifacts(),
            "source_sha256": source_artifacts(args.repo),
            "plugin_sha256": build_artifacts(args.app),
            "build_configuration": build_configuration(args.app),
            "binary_sha256": sha256(args.binary),
            "performance_controls": runtime_controls(),
            **collect_environment(args.root, args.runtime, args.model),
        },
    }
    bindings = (
        require_engine_bindings(
            args.root, args.model, manifest["environment"]["model_sha256"], cells
        )
        if args.runtime == "nvidia"
        else {}
    )
    write_json(manifest_path, manifest)
    for cell in cells:
        for mode in modes:
            fps = 0 if mode == "throughput" else 30
            entry = {"cell": cell, "mode": mode, "runs": []}
            if args.runtime == "nvidia":
                entry["engine_binding"] = bindings[cell]
            manifest["cells"].append(entry)
            entry["warmup"] = run_one(args, cell, fps, args.warmup_seconds, mode + "-warmup")
            write_json(manifest_path, manifest)
            for index in range(1, 4):
                entry["runs"].append(run_one(args, cell, fps, args.seconds, f"{mode}-{index}"))
                entry["summary"] = summarize_cell(entry["runs"])
                write_json(manifest_path, manifest)
    manifest["finished_utc"] = datetime.now(UTC).isoformat()
    write_json(manifest_path, manifest)
    raise SystemExit(
        0 if all(e["warmup"]["valid"] and e["summary"]["valid"] for e in manifest["cells"]) else 1
    )


if __name__ == "__main__":
    main()
