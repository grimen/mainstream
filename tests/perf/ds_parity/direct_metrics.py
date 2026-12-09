#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
import argparse
import json
import re
import statistics
import subprocess
from pathlib import Path

from engine_binding import require as require_engine_bindings
from environment import compiled_cache, sha256
from run_benchmark import build_configuration, git_revision, harness_artifacts, runtime_controls
from run_e2e import number

CELLS = ("n1_b1_tracker0", "n4_b4_tracker0", "n8_b8_tracker0", "n4_b4_tracker1", "n16_b16_tracker0")
HARNESS = Path(__file__).resolve().parent


def provider_metrics(text, batch, seconds, graph):
    failures = []
    rows = [line[16:] for line in text.splitlines() if line.startswith("PROVIDER_RESULT ")]
    try:
        timing = json.loads(rows[0]) if len(rows) == 1 else {}
    except json.JSONDecodeError:
        timing = {}
    counters = [
        {key: int(value) for key, value in re.findall(r"([a-z]+)=(\d+)", line)}
        for line in text.splitlines()
        if "mainstream-migraphx-graph:" in line
    ]
    if timing.get("status") != "complete" or timing.get("batch") != batch:
        failures.append("status_or_shape")
    if timing.get("input_device") is not True or timing.get("output_device") is not True:
        failures.append("device_io_unconfirmed")
    if timing.get("warmup_calls", 0) < 10 or timing.get("graph_requested") != graph:
        failures.append("warmup_or_mode")
    duration, calls, rate = (
        timing.get(key) for key in ("measured_seconds", "completed_calls", "infer_fps")
    )
    if not all(number(value) and value > 0 for value in (duration, calls, rate)):
        failures.append("invalid_timing")
    elif duration < seconds or abs(rate - calls * batch / duration) > max(1, rate) * 0.00001:
        failures.append("duration_or_rate")
    if graph and (
        len(counters) != 1
        or any(
            c.get("captures") != 1
            or c.get("replays", 0) <= 0
            or c.get("ordinary") != 2
            or c.get("fallbacks") != 0
            or c.get("disabled") != 0
            for c in counters
        )
    ):
        failures.append("graph_replay_unconfirmed")
    return {
        "infer_fps": None if failures else rate,
        "timing": timing,
        "graph_counters": counters,
        "failures": failures,
    }


def execution_record(log):
    path = log.with_suffix(".execution.json")
    return (
        {"record": json.loads(path.read_text()), "sha256": sha256(path)} if path.is_file() else {}
    )


def trt_metrics(text, batch, seconds):
    failures = []
    rates = re.findall(r"Throughput:\s*(\d+(?:\.\d+)?)\s*qps", text)
    durations = re.findall(r"Total Host Walltime:\s*(\d+(?:\.\d+)?)\s*s", text)
    shapes = re.findall(r"Input inference shape\s*:\s*images=(\d+)x3x640x640", text)
    if (
        not rates
        or float(rates[-1]) <= 0
        or not durations
        or float(durations[-1]) + 0.001 < seconds
    ):
        failures.append("missing_or_short_timing")
    if shapes != [str(batch)]:
        failures.append("input_shape_mismatch")
    if "Data transfers: Disabled" not in text or "CUDA Graph: Disabled" not in text:
        failures.append("reference_mode_mismatch")
    if "PASSED TensorRT.trtexec" not in text:
        failures.append("reference_incomplete")
    return {
        "infer_fps": None if failures else float(rates[-1]) * batch,
        "measured_seconds": float(durations[-1]) if durations else None,
        "failures": failures,
    }


def parse_rate(path, runtime, batch=1):
    text = path.read_text(errors="replace")
    pattern = (
        r"Rate:\s*(\d+(?:\.\d+)?)\s*inferences/sec"
        if runtime == "amd"
        else r"Throughput:\s*(\d+(?:\.\d+)?)\s*qps"
    )
    matches = re.findall(pattern, text)
    return (batch if runtime == "nvidia" else 1) * float(matches[-1]) if matches else None


def run_series(args):
    if (args.root / args.runtime / "direct-results.json").exists():
        raise SystemExit("direct results already exist; choose an isolated root")
    initial_harness = harness_artifacts()
    manifest_path = args.root / args.runtime / "manifest.json"
    if not manifest_path.is_file():
        manifest_path = args.root / args.runtime / "e2e-manifest.json"
    manifest = json.loads(manifest_path.read_text())
    if sha256(args.root / "assets" / manifest["model"]) != manifest["environment"]["model_sha256"]:
        raise SystemExit("model bytes no longer match the recorded series")
    bindings = (
        require_engine_bindings(
            args.root, manifest["model"], manifest["environment"]["model_sha256"], CELLS
        )
        if args.runtime == "nvidia"
        else {}
    )
    provider_rates = {}
    provider_warmups = {}
    if args.runtime == "amd" and args.provider_repo:
        for index in range(0 if args.provider_seconds else 1, 4):
            command = [
                str(HARNESS / "provider_amd.sh"),
                str(args.root),
                str(args.provider_repo),
                str(args.provider_build),
                str(args.iterations),
                str(index),
                manifest["model"],
            ]
            duration = args.provider_warmup_seconds if index == 0 else args.provider_seconds
            if duration:
                command.append(str(duration))
            rc = subprocess.run(command, check=False).returncode
            for cell in CELLS[:4]:
                log = args.root / args.runtime / cell / f"provider{index}.log"
                text = log.read_text(errors="replace") if log.is_file() else ""
                parsed = provider_metrics(
                    text,
                    int(cell.split("_")[1][1:]),
                    duration,
                    runtime_controls()["MAINSTREAM_MIGRAPHX_GRAPH"] == "1",
                )
                rate, timing = parsed["infer_fps"], parsed["timing"]
                execution = execution_record(log)
                if parsed["failures"] or not execution.get("record", {}).get("artifacts_unchanged"):
                    rc = rc or 1
                if index == 0:
                    provider_warmups[cell] = {
                        "returncode": rc,
                        "log_sha256": sha256(log),
                        "execution": execution,
                        **parsed,
                    }
                    if rc or rate is None:
                        (args.root / "amd/provider-warmup-failure.json").write_text(
                            json.dumps(provider_warmups, indent=2) + "\n"
                        )
                        raise SystemExit(f"provider warm-up failed for {cell}")
                    continue
                provider_rates.setdefault(cell, []).append(
                    {
                        "returncode": rc,
                        "infer_fps": rate,
                        "log": str(log),
                        "log_sha256": sha256(log),
                        "command": command,
                        "compiled_cache": compiled_cache(args.root),
                        "benchmark_binary_sha256": sha256(args.root / "bin/provider_bench"),
                        "timing": timing,
                        "graph_counters": parsed["graph_counters"],
                        "failures": parsed["failures"],
                        "execution": execution,
                    }
                )
    cells = []
    failed = False
    for cell in CELLS:
        rates = []
        runs = []
        warmup = None
        if args.runtime == "nvidia":
            command = [
                str(HARNESS / "direct_nvidia.sh"),
                str(args.root),
                cell,
                str(args.warmup_seconds),
                "0",
            ]
            rc = subprocess.run(command, check=False).returncode
            log = args.root / "nvidia" / cell / "direct0.log"
            parsed = trt_metrics(
                log.read_text(errors="replace") if log.is_file() else "",
                int(cell.split("_")[1][1:]),
                args.warmup_seconds,
            )
            rate = parsed["infer_fps"]
            warmup = {
                "command": command,
                "returncode": rc,
                "infer_fps": rate,
                "log_sha256": sha256(log),
                "execution": execution_record(log),
                "metrics": parsed,
            }
            if rc or rate is None:
                failed = True
        for index in range(1, 4):
            if args.runtime == "amd":
                command = [
                    str(HARNESS / "direct_amd.sh"),
                    str(args.root),
                    cell,
                    str(args.iterations),
                    str(index),
                ]
            else:
                command = [
                    str(HARNESS / "direct_nvidia.sh"),
                    str(args.root),
                    cell,
                    str(args.seconds),
                    str(index),
                ]
            rc = subprocess.run(command, check=False).returncode
            log = args.root / args.runtime / cell / f"direct{index}.log"
            batch = int(cell.split("_")[1][1:])
            parsed = (
                trt_metrics(
                    log.read_text(errors="replace") if log.is_file() else "", batch, args.seconds
                )
                if args.runtime == "nvidia"
                else None
            )
            rate = (
                parsed["infer_fps"]
                if parsed
                else parse_rate(log, args.runtime, batch)
                if log.is_file()
                else None
            )
            runs.append(
                {
                    "run": index,
                    "returncode": rc,
                    "infer_fps": rate,
                    "log": str(log),
                    "log_sha256": sha256(log),
                    "command": command,
                    "execution": execution_record(log),
                    "metrics": parsed,
                }
            )
            if rc or rate is None:
                failed = True
            else:
                rates.append(rate)
        provider_values = []
        if cell in provider_rates:
            provider_values = [
                run["infer_fps"]
                for run in provider_rates[cell]
                if run["returncode"] == 0 and run["infer_fps"] is not None
            ]
            if len(provider_values) != 3:
                failed = True
        infer_fps = (
            statistics.median(provider_values)
            if len(provider_values) == 3
            else statistics.median(rates)
            if len(rates) == 3
            and not provider_rates
            and args.runtime == "nvidia"
            and warmup
            and warmup["returncode"] == 0
            and warmup["infer_fps"] is not None
            else None
        )
        cells.append(
            {
                "cell": cell,
                "runs": runs,
                "valid_run_count": len(rates),
                "infer_fps": infer_fps,
                "backend_infer_fps": statistics.median(rates) if len(rates) == 3 else None,
                "provider_valid_run_count": len(provider_values) if provider_rates else None,
                "provider_runs": provider_rates.get(cell, []),
                "provider_warmup": provider_warmups.get(cell),
                "warmup": warmup,
                "engine_binding": bindings.get(cell),
                "run_fps_min": min(rates) if rates else None,
                "run_fps_max": max(rates) if rates else None,
            }
        )
    result = {
        "schema": 1,
        "runtime": args.runtime,
        "model": manifest["model"],
        "model_sha256": manifest["environment"]["model_sha256"],
        "iterations": args.iterations if args.runtime == "amd" else None,
        "seconds": args.seconds if args.runtime == "nvidia" else None,
        "provider_seconds": args.provider_seconds if args.runtime == "amd" else None,
        "performance_controls": runtime_controls(),
        "harness_sha256": initial_harness,
        "harness_unchanged": initial_harness == harness_artifacts(),
        "provider_artifacts": {
            "repo_revision": git_revision(args.provider_repo),
            "provider_source_sha256": sha256(
                args.provider_repo / "src/libs/infer/providers/migraphx/provider_migraphx.c"
            ),
            "library_sha256": sha256(
                args.provider_build / "libs/infer/providers/migraphx/libprovider_migraphx.a"
            ),
            "build_configuration": build_configuration(
                args.provider_build / "apps/mainstream-app/deepstream-app"
            ),
        }
        if args.runtime == "amd" and args.provider_repo
        else None,
        "cells": cells,
    }
    path = args.root / args.runtime / "direct-results.json"
    path.write_text(json.dumps(result, indent=2) + "\n")
    print(path)
    if failed or not result["harness_unchanged"]:
        raise SystemExit(1)


def merge(args):
    from direct_audit import audit_series

    amd = json.loads((args.amd_root / "amd/direct-results.json").read_text())
    nvidia = json.loads((args.nvidia_root / "nvidia/direct-results.json").read_text())
    if amd["model"] != nvidia["model"] or amd["model_sha256"] != nvidia["model_sha256"]:
        raise SystemExit("direct inference series model identity mismatch")
    audits = {
        "amd": audit_series(args.amd_root, "amd", args.audit_seconds),
        "nvidia": audit_series(
            args.nvidia_root, "nvidia", args.audit_seconds, args.allow_unbound_engine
        ),
    }
    output = {
        "_series": {
            "model": amd["model"],
            "model_sha256": amd["model_sha256"],
            "audited_seconds": args.audit_seconds,
            "source_results_sha256": {name: audit["sha256"] for name, audit in audits.items()},
            "nvidia_engine_binding": audits["nvidia"]["engine_binding"],
            "performance_controls": {
                "amd": amd.get("performance_controls", {}),
                "nvidia": nvidia.get("performance_controls", {}),
            },
        }
    }
    output["_audit"] = audits
    for cell in CELLS:
        amd_cell = audits["amd"]["cells"].get(cell, {})
        nvidia_cell = audits["nvidia"]["cells"].get(cell, {})
        output[cell] = {
            "amd_infer": None if cell == "n16_b16_tracker0" else amd_cell.get("infer_fps"),
            "nvidia_infer": nvidia_cell.get("infer_fps"),
        }
        if cell == "n16_b16_tracker0":
            output[cell]["note"] = (
                "AMD uses inference capacity four; same-shape B16 direct comparison is unavailable"
            )
    args.output.write_text(json.dumps(output, indent=2) + "\n")
    print(args.output)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", choices=("amd", "nvidia"))
    parser.add_argument("--root", type=Path)
    parser.add_argument("--seconds", type=int, default=30)
    parser.add_argument("--iterations", type=int, default=1000)
    parser.add_argument("--merge", action="store_true")
    parser.add_argument("--audit-seconds", type=int, default=300)
    parser.add_argument("--amd-root", type=Path)
    parser.add_argument("--nvidia-root", type=Path)
    parser.add_argument("--output", type=Path)
    parser.add_argument("--provider-repo", type=Path)
    parser.add_argument("--provider-build", type=Path)
    parser.add_argument("--provider-seconds", type=int, default=0)
    parser.add_argument("--provider-warmup-seconds", type=int, default=30)
    parser.add_argument("--warmup-seconds", type=int, default=30)
    parser.add_argument(
        "--allow-unbound-engine",
        action="store_true",
        help="audit evidence recorded before engine build records existed; "
        "the result is marked unbound",
    )
    args = parser.parse_args()
    if args.merge:
        if not args.amd_root or not args.nvidia_root or not args.output:
            parser.error("--merge requires --amd-root, --nvidia-root, and --output")
        if args.audit_seconds < 1:
            parser.error("--audit-seconds must be positive")
        merge(args)
        return
    if not args.runtime or not args.root:
        parser.error("--runtime and --root are required for a direct series")
    args.root = args.root.resolve()
    if args.runtime == "amd" and bool(args.provider_repo) != bool(args.provider_build):
        parser.error("--provider-repo and --provider-build must be supplied together")
    if args.provider_seconds < 0 or args.provider_warmup_seconds < 1 or args.warmup_seconds < 1:
        parser.error("provider durations must be positive, or zero to use fixed iterations")
    run_series(args)


if __name__ == "__main__":
    main()
