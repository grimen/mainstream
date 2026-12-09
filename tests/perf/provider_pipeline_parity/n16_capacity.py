#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Separate N16/mux16 configuration supplement with explicit supported capacity eight."""

import argparse
import json
import math
import os
import statistics
import subprocess
import sys
from datetime import UTC, datetime
from pathlib import Path

CELL = "n16_b16_tracker0"


def capacity_summary(rows):
    result = dict(status="incomplete", sources=16, mux_batch=16, inference_capacity=8)
    if (
        len(rows) != 6
        or len({r.get("model_sha256") for r in rows}) != 1
        or any(not r.get("model_sha256") for r in rows)
    ):
        return result
    medians = {}
    for kind in ("pipeline", "provider"):
        group = [r for r in rows if r.get("kind") == kind]
        if (
            len(group) != 3
            or {r.get("run") for r in group} != {1, 2, 3}
            or any(
                not r.get("valid")
                or r.get("failures")
                or r.get("capacity") != 8
                or r.get("seconds", 0) < 300
                or not isinstance(r.get("rate"), (int, float))
                or not math.isfinite(r["rate"])
                or r["rate"] <= 0
                or kind == "pipeline"
                and (r.get("sources"), r.get("mux_batch")) != (16, 16)
                for r in group
            )
        ):
            return result
        rates = [r["rate"] for r in group]
        medians[kind] = statistics.median(rates)
        result[kind + "_fps"] = medians[kind]
        result[kind + "_range"] = [min(rates), max(rates)]
    result.update(
        status="complete", pipeline_provider_ratio=medians["pipeline"] / medians["provider"]
    )
    return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("root", "baseline", "repo", "app", "resource-observer", "receipt-binary"):
        parser.add_argument("--" + key, type=Path, required=True)
    args = parser.parse_args()
    for key in ("root", "baseline", "repo", "app", "resource_observer", "receipt_binary"):
        setattr(args, key, getattr(args, key).resolve())
    sys.path.insert(0, str(args.repo / "tests/perf/provider_pipeline_parity"))
    from final_protocol import CONTROLS, captured_controls, freeze, resource_one
    from run_comparison import LEGACY, gpu_evidence, provider_one
    from stage_summary import stage_costs

    sys.path.insert(0, str(LEGACY))
    from environment import collect_environment, sha256
    from observed import execute
    from run_e2e import run_one, validate_pgie
    from stage_receipts import validate_receipts

    baseline = json.loads((args.baseline / "final-comparison.json").read_text())
    if not baseline.get("complete") or not baseline.get("sustained"):
        parser.error("complete canonical evidence is required before this supplement")
    if any(
        os.environ.get(key)
        for key in (
            "LD_PRELOAD",
            "MAINSTREAM_PERF_RESOURCES",
            "PARITY_E2E_NO_MSGCONV",
            "PARITY_E2E_TRACE",
        )
    ):
        parser.error("run without an inherited observer or ablation")
    subprocess.run(
        [
            sys.executable,
            str(args.repo / "tests/perf/provider_pipeline_parity/prepare_root.py"),
            "--root",
            str(args.root),
            "--seed",
            str(args.baseline),
            "--parser-library",
            str(args.baseline / "assets/libnvdsinfer_custom_impl_Yolo.so"),
        ],
        check=True,
    )
    args.runtime, args.model, args.cells, args.discard_seconds = "amd", "yolov8s.onnx", [CELL], 10
    args.binary, args.provider_binary = (
        args.root / "bin/e2e_bench",
        args.root / "bin/provider_bench",
    )
    pgie = args.root / "amd" / CELL / "pgie.txt"
    text = pgie.read_text()
    if text.count("batch-size=16\n") != 1:
        parser.error("unexpected initial PGIE configuration")
    pgie.write_text(text.replace("batch-size=16\n", "batch-size=8\n"))
    if validate_pgie(pgie, args.root, args.model, 8):
        parser.error("capacity-eight PGIE configuration mismatch")
    os.environ.update(
        CONTROLS,
        GST_PLUGIN_PATH=str(args.app.parents[2] / "gst-plugins"),
        GST_REGISTRY=str(args.root / "gst-registry.bin"),
        MAINSTREAM_MXR_CACHE=str(args.root / "amd/mxr-cache"),
    )
    frozen = freeze(args)
    # Explicit exits: these gates must also hold under ``python -O``.
    for key in ("full_source_closure", "plugins", "assets"):
        if frozen[key] != baseline["identity"][key]:
            raise SystemExit(f"{key} differs from the canonical run")
    if set(frozen["binaries"].values()) != set(baseline["identity"]["binaries"].values()):
        raise SystemExit("benchmark binaries differ from the canonical run")
    if captured_controls() != baseline["performance_controls"]:
        raise SystemExit("performance controls differ from the canonical run")
    canonical = next(row for row in baseline["summary"] if row["cell"] == CELL)
    manifest = dict(
        protocol="n16-mux16-capacity8-v1",
        identity=frozen,
        external_controllers={
            str(Path(__file__)): sha256(Path(__file__)),
            "stage_summary.py": sha256(Path(stage_costs.__code__.co_filename)),
        },
        baseline_sha256=sha256(args.baseline / "final-comparison.json"),
        canonical_capacity4_fps=canonical["gpu_fps"],
        controls=captured_controls(),
        environment=collect_environment(args.root, "amd", args.model),
        started_utc=datetime.now(UTC).isoformat(),
        rows=[],
    )
    output = args.root / "capacity-comparison.json"

    def save():
        manifest["summary"] = capacity_summary(
            [r for r in manifest["rows"] if r["kind"] in ("pipeline", "provider")]
        )
        output.write_text(json.dumps(manifest, indent=2) + "\n")

    def check():
        if freeze(args) != frozen:
            raise SystemExit("source, binary, model or configuration changed")
        if (
            sha256(Path(__file__)) != manifest["external_controllers"][str(Path(__file__))]
            or sha256(Path(stage_costs.__code__.co_filename))
            != manifest["external_controllers"]["stage_summary.py"]
        ):
            raise SystemExit("supplement controller changed")

    def pipeline(kind, seconds, run=0, fps=0):
        check()
        tag = f"{kind}-{run}"
        evidence = (
            resource_one(args, CELL, seconds, tag)
            if kind == "resources"
            else run_one(args, CELL, fps, seconds, tag)
        )
        path = args.root / "amd" / CELL / (tag + ".json")
        log = path.with_suffix(".log").read_text()
        stages = stage_costs(log, 8)
        decode = gpu_evidence(log)
        failures = evidence["failures"] + decode["failures"]
        if stages["executed_samples"] != sum(row["samples"] for row in decode["counters"]):
            failures.append("gpu_decode_sample_coverage")
        if stages["executed_samples"] < evidence["result"]["measured_frames"]:
            failures.append("primary_sample_coverage")
        evidence.update(
            actual_inference_capacity=8,
            mux_batch=16,
            stages=stages,
            gpu_decode=decode,
            controls=captured_controls(),
            failures=failures,
            valid=not failures,
        )
        path.write_text(json.dumps(evidence, indent=2) + "\n")
        manifest["rows"].append(
            dict(
                kind=kind,
                run=run,
                seconds=seconds,
                fps=fps,
                sources=16,
                mux_batch=16,
                capacity=8,
                rate=evidence["result"]["pipeline_fps"],
                valid=not failures,
                failures=failures,
                model_sha256=frozen["assets"][args.model],
                evidence=str(path.relative_to(args.root)),
                evidence_sha256=sha256(path),
            )
        )
        save()
        check()
        print(kind, run, evidence["result"]["pipeline_fps"], failures, flush=True)
        if failures:
            raise SystemExit("invalid configuration observation; evidence preserved")
        return evidence["result"]["pipeline_fps"]

    def provider(seconds, kind, run=0):
        check()
        args.seconds = seconds
        evidence, path = provider_one(args, 8, f"{kind}-{run}")
        manifest["rows"].append(
            dict(
                kind=kind,
                run=run,
                seconds=seconds,
                capacity=8,
                rate=evidence["infer_fps"],
                valid=not evidence["failures"],
                failures=evidence["failures"],
                model_sha256=frozen["assets"][args.model],
                evidence=str(path.relative_to(args.root)),
                evidence_sha256=sha256(path),
            )
        )
        save()
        check()
        print(kind, run, evidence["infer_fps"], evidence["failures"], flush=True)
        if evidence["failures"]:
            raise SystemExit("invalid provider observation")

    save()
    clip = args.root / "finite.mp4"
    clip_command = [
        "ffmpeg",
        "-v",
        "error",
        "-nostdin",
        "-i",
        str(args.root / "assets/sample_1080p_h264_x8.mp4"),
        "-t",
        "2",
        "-map",
        "0:v:0",
        "-an",
        "-c",
        "copy",
        str(clip),
    ]
    subprocess.run(clip_command, check=True)
    frames = int(
        subprocess.check_output(
            [
                "ffprobe",
                "-v",
                "error",
                "-count_frames",
                "-select_streams",
                "v:0",
                "-show_entries",
                "stream=nb_read_frames",
                "-of",
                "default=nw=1:nk=1",
                str(clip),
            ],
            text=True,
        )
    )
    finite_log = args.root / "finite.log"
    execution = execute(
        [
            str(args.receipt_binary),
            "amd",
            str(clip),
            str(pgie),
            "16",
            "16",
            "8",
            "0",
            str(args.root / "assets/msgconv.ini"),
        ],
        "amd",
        finite_log,
        90,
        [args.receipt_binary, clip, pgie],
    )
    receipts = validate_receipts(finite_log.read_text(), 16, frames, 8, "amd")
    manifest["finite"] = dict(
        execution=execution,
        receipts=receipts,
        clip_sha256=sha256(clip),
        frames=frames,
        clip_command=clip_command,
    )
    save()
    if (
        not receipts["valid"]
        or execution["returncode"]
        or execution["timeout"]
        or not execution["artifacts_unchanged"]
        or gpu_evidence(finite_log.read_text())["failures"]
    ):
        raise SystemExit("finite configuration check failed")
    pipeline("warmup", 30)
    provider(30, "provider_warmup")
    probe = statistics.median(pipeline("probe", 20, run) for run in (1, 2, 3))
    manifest["probe_median_fps"] = probe
    pipeline("resources", 30)
    pipeline("latency", 30, fps=30)
    if probe < canonical["gpu_fps"] * 1.03:
        manifest.update(
            complete=True,
            sustained=False,
            outcome="no useful diagnostic gain",
            finished_utc=datetime.now(UTC).isoformat(),
        )
        save()
        return
    for run in (1, 2, 3):
        for kind in ("pipeline", "provider") if run % 2 else ("provider", "pipeline"):
            if kind == "pipeline":
                pipeline(kind, 300, run)
            else:
                provider(300, kind, run)
    manifest.update(complete=True, sustained=True, finished_utc=datetime.now(UTC).isoformat())
    save()


if __name__ == "__main__":
    main()
