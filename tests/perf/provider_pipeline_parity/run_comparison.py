#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Matched AMD-only observations using the unchanged, audited message-probe harness."""
# Explicit path setup precedes imports of the unchanged shared harness.
# ruff: noqa: E402

import argparse
import json
import math
import os
import re
import statistics
import subprocess
import sys
import time
from datetime import UTC, datetime
from pathlib import Path

LEGACY = Path(__file__).resolve().parents[1] / "ds_parity"
sys.path.insert(0, str(LEGACY))
from direct_metrics import provider_metrics
from environment import compiled_cache, sha256
from run_benchmark import build_artifacts, build_configuration, runtime_controls, source_artifacts
from run_e2e import run_one, snapshot, telemetry, validate_pgie

CELLS = ("n1_b1_tracker0", "n4_b4_tracker0", "n8_b8_tracker0", "n4_b4_tracker1", "n16_b16_tracker0")


def effective_batch(cell):
    # Frozen engine policy: full mux 16 is chunked into inference capacity four.
    return 4 if cell == "n16_b16_tracker0" else int(cell.split("_")[1][1:])


def gpu_evidence(text):
    counters = [
        dict((k, int(v)) for k, v in re.findall(r"(calls|samples|fallbacks)=(\d+)", line))
        for line in text.splitlines()
        if line.startswith("mainstream-nvinfer-yolo-gpu:")
    ]
    valid = (
        bool(counters)
        and sum(c.get("samples", 0) for c in counters) > 0
        and all(c.get("calls", 0) > 0 and c.get("fallbacks") == 0 for c in counters)
    )
    return {"counters": counters, "failures": [] if valid else ["gpu_decode_coverage"]}


def summarize(rows, cell):
    batch = effective_batch(cell)
    selected = [
        r
        for r in rows
        if r["kind"] == "provider"
        and r["batch"] == batch
        or r["kind"] != "provider"
        and r["cell"] == cell
    ]
    result = {"cell": cell, "effective_batch": batch, "target_status": "incomplete"}
    hashes = {r["model_sha256"] for r in selected}
    if len(hashes) != 1:
        return result
    medians = {}
    for kind in ("gpu", "provider", "cpu"):
        group = [r for r in selected if r["kind"] == kind]
        if not group and kind == "cpu":
            continue
        if (
            len(group) != 3
            or {r["run"] for r in group} != {1, 2, 3}
            or any(
                not r["valid"]
                or r["failures"]
                or not isinstance(r["rate"], (int, float))
                or not math.isfinite(r["rate"])
                or r["rate"] <= 0
                or r["batch"] != batch
                for r in group
            )
        ):
            return result
        rates = [r["rate"] for r in group]
        medians[kind] = statistics.median(rates)
        result[kind + "_fps"] = medians[kind]
        result[kind + "_range"] = [min(rates), max(rates)]
    ratio = medians["gpu"] / medians["provider"]
    result.update(
        pipeline_provider_ratio=ratio,
        gap_fraction=1 - ratio,
        target_status="met" if ratio >= 0.95 else "residual_gap",
    )
    if "cpu" in medians:
        result["cpu_gpu_speedup"] = medians["gpu"] / medians["cpu"]
    return result


def identity(args):
    return {
        "sources": source_artifacts(args.repo),
        "plugins": build_artifacts(args.app),
        "build": build_configuration(args.app),
        "binaries": {str(p): sha256(p) for p in (args.binary, args.provider_binary)},
        "assets": {
            p.name: sha256(p) for p in sorted((args.root / "assets").iterdir()) if p.is_file()
        },
        "pgie": {cell: sha256(args.root / "amd" / cell / "pgie.txt") for cell in args.cells},
        "controller": sha256(Path(__file__)),
        "legacy_harness": {
            p.name: sha256(p) for p in LEGACY.iterdir() if p.suffix in (".py", ".c", ".h")
        },
    }


def provider_one(args, batch, tag):
    directory = args.root / "provider" / f"b{batch}"
    directory.mkdir(parents=True, exist_ok=True)
    log = directory / (tag + ".log")
    journal = directory / (tag + ".resources.jsonl")
    command = [
        str(args.provider_binary),
        str(args.root / "assets" / args.model),
        str(args.root / "amd/mxr-cache"),
        str(batch),
        "1000",
        str(args.seconds),
    ]
    record = {
        "command": command,
        "started_utc": datetime.now(UTC).isoformat(),
        "cache_before": compiled_cache(args.root),
    }
    with log.open("w") as stream, journal.open("w") as resources:
        process = subprocess.Popen(command, stdout=stream, stderr=subprocess.STDOUT)
        deadline = time.monotonic() + args.seconds + 90
        try:
            while process.poll() is None:
                row = {
                    "monotonic_us": int(time.monotonic() * 1e6),
                    "process": snapshot(process.pid),
                    "telemetry": telemetry("amd"),
                }
                resources.write(json.dumps(row) + "\n")
                resources.flush()
                if time.monotonic() >= deadline:
                    raise TimeoutError("provider deadline")
                try:
                    process.wait(timeout=1)
                except subprocess.TimeoutExpired:
                    pass
        finally:
            if process.poll() is None:
                process.terminate()
                try:
                    process.wait(timeout=15)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()
        record["returncode"] = process.returncode
    parsed = provider_metrics(log.read_text(), batch, args.seconds, True)
    record.update(
        parsed,
        finished_utc=datetime.now(UTC).isoformat(),
        log_sha256=sha256(log),
        resources_sha256=sha256(journal),
        cache_after=compiled_cache(args.root),
    )
    if record["returncode"]:
        record["failures"].append("nonzero_exit")
    path = directory / (tag + ".json")
    path.write_text(json.dumps(record, indent=2) + "\n")
    return record, path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("root", "repo", "app", "binary", "provider-binary"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--cells", default=",".join(CELLS[:3]))
    parser.add_argument("--model", default="yolov8s.onnx")
    parser.add_argument("--seconds", type=int, default=300)
    parser.add_argument("--discard-seconds", type=int, default=10)
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--include-cpu", action="store_true")
    args = parser.parse_args()
    args.runtime = "amd"
    args.cells = args.cells.split(",")
    if (
        not args.cells
        or not set(args.cells) <= set(CELLS)
        or len(set(args.cells)) != len(args.cells)
        or not 1 <= args.seconds <= 3600
        or not 0 <= args.discard_seconds <= 300
        or not 1 <= args.runs <= 3
    ):
        parser.error("invalid cells, duration or run count")
    for key in ("root", "repo", "app", "binary", "provider_binary"):
        setattr(args, key, getattr(args, key).resolve())
    output = args.root / "comparison.json"
    if output.exists():
        parser.error("comparison exists; choose an isolated root")
    for cell in args.cells:
        errors = validate_pgie(
            args.root / "amd" / cell / "pgie.txt",
            args.root,
            args.model,
            int(cell.split("_")[1][1:]),
        )
        if errors:
            parser.error(f"{cell}: {errors}")
    required = (args.binary, args.provider_binary, args.app, args.root / "assets" / args.model)
    if any(not p.is_file() for p in required):
        parser.error("missing binary or model")
    os.environ.update(
        GST_PLUGIN_PATH=str(args.app.parents[2] / "gst-plugins"),
        GST_REGISTRY=str(args.root / "gst-registry.bin"),
        HIP_VISIBLE_DEVICES="0",
        MAINSTREAM_VA_RENDER_DEVICE="128",
        MAINSTREAM_545_HARDWARE="1",
        MAINSTREAM_MXR_CACHE=str(args.root / "amd/mxr-cache"),
        MAINSTREAM_MIGRAPHX_GRAPH="1",
        MAINSTREAM_NVINFER_OVERLAP="1",
        MAINSTREAM_NVINFER_TIMING="1",
    )
    if any(os.environ.get(k) for k in ("PARITY_E2E_NO_MSGCONV", "PARITY_E2E_TRACE")):
        parser.error("ablations require a separate diagnostic controller")
    frozen = identity(args)
    manifest = {
        "schema": 1,
        "protocol": "amd-provider-pipeline-v1",
        "identity": frozen,
        "arguments": sys.argv,
        "started_utc": datetime.now(UTC).isoformat(),
        "rows": [],
    }

    def save():
        manifest["summary"] = [summarize(manifest["rows"], cell) for cell in args.cells]
        output.write_text(json.dumps(manifest, indent=2, allow_nan=False) + "\n")

    save()
    for index in range(1, args.runs + 1):
        tasks = [
            (kind, cell)
            for cell in args.cells
            for kind in (("cpu", "gpu") if args.include_cpu else ("gpu",))
        ]
        tasks += [("provider", batch) for batch in sorted({effective_batch(c) for c in args.cells})]
        if index % 2 == 0:
            tasks.reverse()
        for kind, cell in tasks:
            os.environ["MAINSTREAM_NVINFER_YOLO_GPU"] = "0" if kind == "cpu" else "1"
            if identity(args) != frozen:
                raise SystemExit("source, binary, configuration or asset identity changed")
            batch = cell if kind == "provider" else effective_batch(cell)
            tag = f"{kind}-{index}"
            if kind == "provider":
                evidence, path = provider_one(args, batch, tag)
                rate, failures = evidence["infer_fps"], evidence["failures"]
            else:
                evidence = run_one(args, cell, 0, args.seconds, tag)
                path = args.root / "amd" / cell / (tag + ".json")
                rate, failures = evidence["result"].get("pipeline_fps"), list(evidence["failures"])
                if kind == "gpu":
                    evidence["gpu_decode"] = gpu_evidence(path.with_suffix(".log").read_text())
                    failures += evidence["gpu_decode"]["failures"]
            row = {
                "kind": kind,
                "cell": cell,
                "batch": batch,
                "run": index,
                "rate": rate,
                "valid": not failures,
                "failures": failures,
                "evidence": str(path.relative_to(args.root)),
                "model_sha256": frozen["assets"][args.model],
                "controls": {
                    **runtime_controls(),
                    "MAINSTREAM_NVINFER_YOLO_GPU": os.environ["MAINSTREAM_NVINFER_YOLO_GPU"],
                },
            }
            evidence["comparison_controls"] = row["controls"]
            path.write_text(json.dumps(evidence, indent=2) + "\n")
            row["evidence_sha256"] = sha256(path)
            manifest["rows"].append(row)
            save()
            print(kind, cell, index, rate, failures, flush=True)
            if failures or identity(args) != frozen:
                raise SystemExit("invalid observation; evidence preserved")
    manifest["finished_utc"] = datetime.now(UTC).isoformat()
    manifest["sustained"] = args.seconds >= 300 and args.runs == 3
    save()


if __name__ == "__main__":
    main()
