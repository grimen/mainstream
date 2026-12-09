#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Frozen full-graph AMD/provider comparison, latency and resource follow-up."""

# ruff: noqa: E402
import argparse
import json
import os
import subprocess
import sys
from datetime import UTC, datetime
from pathlib import Path

from run_comparison import (
    CELLS,
    LEGACY,
    effective_batch,
    gpu_evidence,
    identity,
    provider_one,
    summarize,
)

sys.path.insert(0, str(LEGACY))
from environment import collect_environment, sha256
from resource_audit import audit_counter_samples
from run_benchmark import runtime_controls
from run_e2e import run_one, validate_pgie

CONTROLS = {
    "HIP_VISIBLE_DEVICES": "0",
    "MAINSTREAM_VA_RENDER_DEVICE": "128",
    "MAINSTREAM_545_HARDWARE": "1",
    "MAINSTREAM_MIGRAPHX_GRAPH": "1",
    "MAINSTREAM_NVINFER_OVERLAP": "1",
    "MAINSTREAM_NVINFER_TIMING": "1",
    "MAINSTREAM_NVINFER_YOLO_GPU": "1",
    "MAINSTREAM_CONVERT_STREAM_WAIT": "1",
    "MAINSTREAM_CONVERT_VA_READY": "1",
    "MAINSTREAM_CONVERT_PRIVATE_STREAM": "1",
}


def captured_controls():
    return {**runtime_controls(), **{key: os.environ.get(key) for key in CONTROLS}}


SOURCE_TREES = (
    "src",
    "includes",
    "tools/yolo_deepstream/deepstream_yolo/nvdsinfer_custom_impl_Yolo",
)


def source_closure(root):
    return {
        str(p.relative_to(root)): sha256(p)
        for tree in SOURCE_TREES
        for p in sorted((root / tree).rglob("*"))
        if p.is_file()
        and (
            p.suffix in (".c", ".cpp", ".cu", ".h", ".hpp", ".cmake") or p.name == "CMakeLists.txt"
        )
    }


def counter_file(directory, tag, pid=None):
    return directory / f"{tag}.api.{pid if pid is not None else '%p'}.jsonl"


def counter_samples(directory, tag, pid):
    rows = [json.loads(line) for line in counter_file(directory, tag, pid).read_text().splitlines()]
    if not rows or any(row.get("pid") != pid for row in rows):
        raise ValueError("resource samples do not belong to the benchmark PID")
    return rows


def resource_one(args, cell, seconds, tag):
    directory = args.root / "amd" / cell
    os.environ["LD_PRELOAD"] = str(args.resource_observer)
    os.environ["MAINSTREAM_PERF_RESOURCES"] = str(counter_file(directory, tag))
    try:
        evidence = run_one(args, cell, 0, seconds, tag)
    finally:
        os.environ.pop("LD_PRELOAD")
        os.environ.pop("MAINSTREAM_PERF_RESOURCES")
    pid = evidence["process_pid"]
    samples = counter_samples(directory, tag, pid)
    audited = audit_counter_samples(samples, "api", pid, evidence["result"], seconds)
    evidence["api_counters"] = audited
    counters = counter_file(directory, tag, pid)
    evidence["api_counters_file"] = dict(
        path=str(counters.relative_to(args.root)), sha256=sha256(counters)
    )
    evidence["observer"] = dict(
        path=str(args.resource_observer),
        sha256=sha256(args.resource_observer),
        pattern=str(counter_file(directory, tag)),
        pid=pid,
    )
    evidence["failures"] += audited["failures"]
    return evidence


def execution_plan(cells, seconds, runs):
    if (
        len(cells) != len(CELLS)
        or set(cells) != set(CELLS)
        or not 1 <= seconds <= 3600
        or not 1 <= runs <= 3
    ):
        raise ValueError("exact five-cell scope, positive duration and one to three runs required")
    plan = []

    def task(kind, cell, run, duration, fps=0):
        plan.append(
            dict(
                kind=kind,
                cell=cell,
                batch=cell if isinstance(cell, int) else effective_batch(cell),
                run=run,
                seconds=duration,
                fps=fps,
            )
        )

    for cell in cells:
        task("warmup_pipeline", cell, 0, min(30, seconds))
    for batch in (1, 4, 8):
        task("warmup_provider", batch, 0, min(30, seconds))
    for run in range(1, runs + 1):
        group = [("gpu", c) for c in cells] + [("provider", b) for b in (1, 4, 8)]
        for kind, cell in group if run % 2 else reversed(group):
            task(kind, cell, run, seconds)
    for cell in cells:
        task("latency", cell, 1, seconds, 30)
    for cell in ("n8_b8_tracker0", "n16_b16_tracker0"):
        task("resource", cell, 1, min(900, 3 * seconds))
    return plan


def freeze(args):
    frozen = identity(args)
    frozen["full_source_closure"] = source_closure(args.repo)
    frozen["final_controller"] = {p.name: sha256(p) for p in Path(__file__).parent.glob("*.py")}
    frozen["resource_observer"] = sha256(args.resource_observer)
    return frozen


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("root", "repo", "app", "resource-observer"):
        parser.add_argument("--" + name, type=Path, required=True)
    parser.add_argument("--seconds", type=int, default=300)
    parser.add_argument("--runs", type=int, default=3)
    args = parser.parse_args()
    for key in ("root", "repo", "app", "resource_observer"):
        setattr(args, key, getattr(args, key).resolve())
    args.runtime, args.model = "amd", "yolov8s.onnx"
    args.cells, args.discard_seconds = list(CELLS), 10
    args.binary, args.provider_binary = (
        args.root / "bin/e2e_bench",
        args.root / "bin/provider_bench",
    )
    try:
        plan = execution_plan(args.cells, args.seconds, args.runs)
    except ValueError as error:
        parser.error(str(error))
    if any(
        os.environ.get(k)
        for k in (
            "LD_PRELOAD",
            "MAINSTREAM_PERF_RESOURCES",
            "PARITY_E2E_NO_MSGCONV",
            "PARITY_E2E_TRACE",
        )
    ):
        parser.error("run without an inherited observer or ablation")
    output = args.root / "final-comparison.json"
    if output.exists():
        parser.error("evidence exists; select a fresh experiment root")
    for cell in args.cells:
        if validate_pgie(
            args.root / "amd" / cell / "pgie.txt",
            args.root,
            args.model,
            int(cell.split("_")[1][1:]),
        ):
            parser.error("configuration mismatch: " + cell)
    if any(
        not p.is_file()
        for p in (args.binary, args.provider_binary, args.app, args.resource_observer)
    ):
        parser.error("missing frozen artifact")
    os.environ.update(
        CONTROLS,
        GST_PLUGIN_PATH=str(args.app.parents[2] / "gst-plugins"),
        GST_REGISTRY=str(args.root / "gst-registry.bin"),
        MAINSTREAM_MXR_CACHE=str(args.root / "amd/mxr-cache"),
    )
    for factory in ("nvstreammux", "nvinfer", "nvmsgconv", "nvurisrcbin", "nvvideoconvert"):
        subprocess.run(["gst-inspect-1.0", factory], check=True, stdout=subprocess.DEVNULL)
    frozen = freeze(args)
    manifest = dict(
        protocol="amd-provider-pipeline-final-v2",
        identity=frozen,
        plan=plan,
        environment=collect_environment(args.root, "amd", args.model),
        performance_controls=captured_controls(),
        launch_environment={
            key: os.environ.get(key)
            for key in (
                "PATH",
                "LD_LIBRARY_PATH",
                "HIP_PATH",
                "ROCM_PATH",
                "GST_PLUGIN_PATH",
                "GST_REGISTRY",
                "MAINSTREAM_MXR_CACHE",
            )
        },
        arguments=sys.argv,
        started_utc=datetime.now(UTC).isoformat(),
        rows=[],
    )

    def save():
        manifest["summary"] = [summarize(manifest["rows"], cell) for cell in args.cells]
        manifest["latency"] = {
            cell: [
                r["observation"]
                for r in manifest["rows"]
                if r["kind"] == "latency" and r["cell"] == cell
            ]
            for cell in args.cells
        }
        output.write_text(json.dumps(manifest, indent=2, allow_nan=False) + "\n")

    save()
    for task in plan:
        if freeze(args) != frozen:
            raise SystemExit("source, binary, build, input or configuration changed")
        args.seconds = task["seconds"]
        kind, cell = task["kind"], task["cell"]
        tag = f"{kind}-{task['run']}"
        if kind in ("provider", "warmup_provider"):
            evidence, path = provider_one(args, task["batch"], tag)
            rate, failures = evidence["infer_fps"], list(evidence["failures"])
        else:
            evidence = (
                resource_one(args, cell, task["seconds"], tag)
                if kind == "resource"
                else run_one(args, cell, task["fps"], task["seconds"], tag)
            )
            path = args.root / "amd" / cell / (tag + ".json")
            decode = gpu_evidence(path.with_suffix(".log").read_text())
            evidence["gpu_decode"] = decode
            rate, failures = (
                evidence["result"].get("pipeline_fps"),
                list(evidence["failures"]) + decode["failures"],
            )
        evidence["final_controls"] = captured_controls()
        evidence["valid"] = not failures
        evidence["failures"] = failures
        path.write_text(json.dumps(evidence, indent=2) + "\n")
        row = dict(
            task,
            rate=rate,
            valid=not failures,
            failures=failures,
            evidence=str(path.relative_to(args.root)),
            evidence_sha256=sha256(path),
            model_sha256=frozen["assets"][args.model],
            controls=captured_controls(),
        )
        if kind == "latency":
            row["observation"] = dict(valid=not failures, result=evidence["result"])
        manifest["rows"].append(row)
        save()
        print(kind, cell, task["run"], rate, failures, flush=True)
        if failures or freeze(args) != frozen:
            raise SystemExit("invalid observation; raw evidence retained")
    manifest.update(
        finished_utc=datetime.now(UTC).isoformat(),
        complete=True,
        sustained=plan[0]["seconds"] == 30
        and args.runs == 3
        and all(t["seconds"] >= 300 for t in plan if t["kind"] in ("gpu", "provider", "latency")),
    )
    save()


if __name__ == "__main__":
    main()
