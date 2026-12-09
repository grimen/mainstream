#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Revalidate immutable evidence before comparing the message-probe series."""

import argparse
import json
import re
from pathlib import Path

from acceptance import acceptance_verdict, evaluate_gates
from compare_results import direct_series_errors
from engine_binding import audit as audit_engine_binding
from engine_binding import combine
from environment import hardware_reference
from run_benchmark import CELLS, sha256, write_json
from run_e2e import number, observe_resources, summarize_cell, validate_csv, validate_result

MODES = ("throughput", "latency")


def series_errors(amd, nvidia):
    errors = []
    required = {(cell, mode) for cell in CELLS for mode in MODES}
    for runtime, manifest in (("amd", amd), ("nvidia", nvidia)):
        entries = [(e.get("cell"), e.get("mode")) for e in manifest.get("cells", [])]
        if set(entries) != required or len(entries) != len(required):
            errors.append(runtime + "_incomplete_or_duplicate_matrix")
        if manifest.get("series") != "msgconv-probe-v1":
            errors.append(runtime + "_wrong_pipeline_series")
        if manifest.get("measured_seconds") != 300:
            errors.append(runtime + "_not_300_seconds")
        for field, minimum in (("discard_seconds", 10), ("warmup_seconds", 30)):
            if not number(manifest.get(field)) or manifest[field] < minimum:
                errors.append(runtime + "_" + field)
    if amd.get("model") != nvidia.get("model") or not amd.get("model"):
        errors.append("model_mismatch")
    for field in ("model_sha256", "source_clip_sha256"):
        left, right = (m.get("environment", {}).get(field) for m in (amd, nvidia))
        if not left or left != right:
            errors.append(field + "_mismatch")
    return errors


def audit_run(root, manifest, entry, run, tag, seconds):
    cell, mode, runtime = entry["cell"], entry["mode"], manifest["runtime"]
    sources, fps = int(cell.split("_")[0][1:]), 0 if mode == "throughput" else 30
    failures = list(run.get("failures", []))
    paths = {}
    for key in ("log", "csv", "resources", "telemetry"):
        item = run.get("files", {}).get(key, {})
        path = (root / item.get("path", "")).resolve()
        expected = (
            root
            / runtime
            / cell
            / (
                tag
                + {
                    "log": ".log",
                    "csv": ".csv",
                    "resources": ".resources.jsonl",
                    "telemetry": ".telemetry.jsonl",
                }[key]
            )
        )
        if (
            path != expected.resolve()
            or not item.get("sha256")
            or sha256(path) != item.get("sha256")
        ):
            failures.append(key + "_path_or_hash_mismatch")
        else:
            paths[key] = path
    result = run.get("result", {})
    text = ""
    if "log" in paths:
        text = paths["log"].read_text(errors="replace")
        rows = [line[7:] for line in text.splitlines() if line.startswith("RESULT ")]
        try:
            recorded = json.loads(rows[0]) if len(rows) == 1 else {}
        except json.JSONDecodeError:
            recorded = {}
        if recorded != result:
            failures.append("result_differs_from_log")
    controls = manifest.get("environment", {}).get("performance_controls")
    if (
        not isinstance(controls, dict)
        or any(
            key not in controls
            for key in (
                "MAINSTREAM_MIGRAPHX_GRAPH",
                "MAINSTREAM_NVINFER_OVERLAP",
                "MAINSTREAM_NVINFER_TIMING",
            )
        )
        or run.get("performance_controls") != controls
    ):
        failures.append("performance_controls_mismatch")
    if (
        runtime == "amd"
        and isinstance(controls, dict)
        and controls.get("MAINSTREAM_MIGRAPHX_GRAPH") == "1"
    ):
        counters = [
            {key: int(value) for key, value in re.findall(r"([a-z]+)=(\d+)", line)}
            for line in text.splitlines()
            if "mainstream-migraphx-graph:" in line
        ]
        if counters != run.get("graph_counters"):
            failures.append("graph_counters_mismatch")
        if not counters or any(
            c.get("captures") != 1
            or c.get("replays", 0) <= 0
            or c.get("fallbacks") != 0
            or c.get("disabled") != 0
            for c in counters
        ):
            failures.append("graph_replay_not_confirmed")
    pgie = root / runtime / cell / "pgie.txt"
    if not run.get("pgie_sha256") or sha256(pgie) != run["pgie_sha256"]:
        failures.append("pgie_identity_mismatch")
    failures.extend(validate_result(result, sources, seconds, fps))
    if run.get("returncode") != 0:
        failures.append("nonzero_exit")
    if "csv" in paths and result:
        failures.extend(validate_csv(paths["csv"], result, fps))
    for field, asset in (
        ("model_sha256", manifest["model"]),
        ("source_clip_sha256", "sample_1080p_h264_x8.mp4"),
        ("custom_parser_sha256", "libnvdsinfer_custom_impl_Yolo.so"),
    ):
        digest = manifest.get("environment", {}).get(field)
        if not digest or run.get("assets_sha256", {}).get(asset) != digest:
            failures.append(field + "_mismatch")
    if not all(
        run.get("assets_sha256", {}).get(name) for name in ("msgconv.ini", "labels_coco.txt")
    ):
        failures.append("missing_probe_asset_hash")
    if not run.get("binary_sha256") or run["binary_sha256"] != manifest.get("environment", {}).get(
        "binary_sha256"
    ):
        failures.append("binary_identity_mismatch")
    if runtime == "amd" and (
        not run.get("compiled_cache")
        or (
            not tag.endswith("warmup")
            and run.get("compiled_cache") != run.get("compiled_cache_after")
        )
    ):
        failures.append("compiled_cache_provenance")
    if runtime == "nvidia" and (
        not run.get("engine_sha256") or run.get("engine_sha256") != run.get("engine_sha256_after")
    ):
        failures.append("engine_provenance")
    resources = {}
    if "resources" in paths:
        try:
            samples = [json.loads(line) for line in paths["resources"].read_text().splitlines()]
            resources = observe_resources(samples, result)
            if not resources["coverage_complete"]:
                failures.append("resource_sampling_incomplete")
        except (json.JSONDecodeError, KeyError, TypeError):
            failures.append("invalid_resource_samples")
    return {
        "valid": not failures,
        "failures": sorted(set(failures)),
        "result": result,
        "resource_summary": resources,
        "files": run.get("files", {}),
        "probe_assets": {
            name: run.get("assets_sha256", {}).get(name)
            for name in ("msgconv.ini", "labels_coco.txt")
        },
    }


def audit_runtime(root, runtime, allow_unbound_engine=False):
    root = root.resolve()
    path = root / runtime / "e2e-manifest.json"
    if not path.is_file():
        return {"manifest": {}, "errors": ["missing_manifest"], "entries": {}}
    manifest = json.loads(path.read_text())
    errors, entries = [], {}
    if manifest.get("runtime") != runtime:
        errors.append("runtime_identity")
    for entry in manifest.get("cells", []):
        cell, mode = entry.get("cell"), entry.get("mode")
        if cell not in CELLS or mode not in MODES:
            errors.append("unknown_cell_or_mode")
            continue
        audited = []
        warmup = audit_run(
            root,
            manifest,
            entry,
            entry.get("warmup", {}),
            mode + "-warmup",
            manifest["warmup_seconds"],
        )
        for index, run in enumerate(entry.get("runs", []), 1):
            audited.append(
                audit_run(
                    root, manifest, entry, run, f"{mode}-{index}", manifest["measured_seconds"]
                )
            )
        summary = summarize_cell(audited)
        if not warmup["valid"] or not summary["valid"]:
            errors.append(cell + ":" + mode + ":incomplete")
        entries[(cell, mode)] = {"summary": summary, "warmup": warmup, "runs": audited}
        if runtime == "nvidia":
            # A stable engine hash says nothing about which model it was built from.
            digests = {
                run.get("engine_sha256")
                for run in [entry.get("warmup", {}), *entry.get("runs", [])]
                if isinstance(run, dict)
            }
            binding = audit_engine_binding(
                root,
                cell,
                manifest.get("model"),
                manifest.get("environment", {}).get("model_sha256"),
                next(iter(digests)) if len(digests) == 1 else None,
                entry.get("engine_binding"),
            )
            entries[(cell, mode)]["engine_binding"] = binding
            if binding["status"] == "mismatch":
                errors.append(cell + ":" + mode + ":engine_binding_mismatch")
            elif binding["status"] != "bound" and not allow_unbound_engine:
                errors.append(cell + ":" + mode + ":engine_unbound")
    return {
        "manifest": manifest,
        "errors": errors,
        "entries": entries,
        "engine_binding": combine(
            entry.get("engine_binding", {}).get("status") for entry in entries.values()
        )
        if runtime == "nvidia"
        else "not_applicable",
    }


def direct_audit_errors(direct):
    series = direct.get("_series", {})
    duration = series.get("audited_seconds")
    errors = []
    if not number(duration) or duration < 300:
        errors.append("direct_sustained_evidence_unaudited")
    for runtime in ("amd", "nvidia"):
        audit = direct.get("_audit", {}).get(runtime)
        if (
            not audit
            or audit.get("errors")
            or not series.get("source_results_sha256", {}).get(runtime)
        ):
            errors.append(runtime + "_direct_audit_incomplete")
    return errors


def resource_audit_state(proof):
    """Map a resource_audit.py proof to a gate state; no proof is unmeasured."""
    if proof is None:
        return "unmeasured"
    valid = isinstance(proof, dict) and proof.get("valid") is True and not proof.get("failures")
    return "pass" if valid else "fail"


def exit_status(output):
    """Zero only for valid evidence whose every gate is measured and met."""
    verdict = output.get("acceptance", "")
    met = verdict == "parity" or verdict.startswith("reference_")
    return 0 if met and not output.get("errors") else 1


def compare(
    amd, nvidia, direct, allow_unbound_engine=False, reference_pair=None, resource_audit=None
):
    errors = series_errors(amd["manifest"], nvidia["manifest"])
    errors.extend("amd:" + error for error in amd["errors"])
    errors.extend("nvidia:" + error for error in nvidia["errors"])
    engine_bindings = [nvidia.get("engine_binding", "unbound")]
    if direct:
        direct_errors = direct_series_errors(amd["manifest"], direct.get("_series", {}))
        direct_errors.extend(direct_audit_errors(direct))
        # Merges written before engine build records existed carry no binding state.
        binding = direct.get("_series", {}).get("nvidia_engine_binding", "unbound")
        engine_bindings.append(binding)
        if binding == "mismatch":
            direct_errors.append("direct_nvidia_engine_binding_mismatch")
        elif binding != "bound" and not allow_unbound_engine:
            direct_errors.append("direct_nvidia_engine_unbound")
        errors.extend(direct_errors)
        if direct_errors:
            direct = {}
    reference = hardware_reference(
        amd["manifest"].get("environment"), nvidia["manifest"].get("environment"), reference_pair
    )
    output = {
        "series": "msgconv-probe-v1",
        "model": amd["manifest"].get("model"),
        "model_sha256": amd["manifest"].get("environment", {}).get("model_sha256"),
        "hardware": reference["description"],
        "hardware_reference": reference,
        "errors": errors,
        "nvidia_engine_binding": combine(engine_bindings),
        "cells": [],
        "resource_audit": resource_audit_state(resource_audit),
    }
    probe_ids = []
    for runtime in (amd, nvidia):
        probe_ids.append(
            {
                tuple(sorted(run["probe_assets"].items()))
                for entry in runtime["entries"].values()
                for run in entry["runs"]
                if run["valid"]
            }
        )
    if len(probe_ids[0]) != 1 or probe_ids[0] != probe_ids[1]:
        errors.append("message_config_or_labels_mismatch")
    for cell in CELLS:
        summaries = {}
        for label, runtime in (("amd", amd), ("nvidia", nvidia)):
            summaries[label] = {
                mode: runtime["entries"].get((cell, mode), {}).get("summary", {}) for mode in MODES
            }
        left, right = summaries["amd"], summaries["nvidia"]
        metrics = direct.get(cell, {})
        gates = evaluate_gates(
            metrics.get("amd_infer"),
            metrics.get("nvidia_infer"),
            left["latency"].get("pipeline_latency_p99_us"),
            right["latency"].get("pipeline_latency_p99_us"),
            left["throughput"].get("zero_copy_ratio"),
        )
        a, n = left["throughput"].get("pipeline_fps"), right["throughput"].get("pipeline_fps")
        output["cells"].append(
            {
                "cell": cell,
                "amd": left,
                "nvidia": right,
                "pipeline_fps_ratio": a / n if number(a) and number(n) and n > 0 else None,
                "gates": gates,
            }
        )
    output["evidence_complete"] = not errors
    states = [gate["status"] for cell in output["cells"] for gate in cell["gates"].values()]
    output["measured_gates"] = (
        "incomplete"
        if errors or "unmeasured" in states
        else "failed"
        if "fail" in states
        else "passed_measured_gates"
    )
    output["acceptance"] = acceptance_verdict(
        errors,
        [*states, output["resource_audit"]],
        output["nvidia_engine_binding"],
        reference["pair_confirmed"],
    )
    # A verdict is never read without the hardware that produced it.
    output["acceptance_hardware"] = reference["description"]
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--amd-root", required=True, type=Path)
    parser.add_argument("--nvidia-root", required=True, type=Path)
    parser.add_argument("--direct-metrics", type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument(
        "--allow-unbound-engine",
        action="store_true",
        help="audit evidence recorded before engine build records existed; "
        "the result is marked unbound",
    )
    parser.add_argument(
        "--resource-audit",
        type=Path,
        help="proof written by resource_audit.py; without it the resource gate is unmeasured",
    )
    parser.add_argument(
        "--reference-pair",
        nargs=2,
        metavar=("AMD_GPU", "NVIDIA_GPU"),
        help="declare the AMD and NVIDIA GPU this comparison is between (not a claim of "
        "equivalent hardware); it holds only when both series recorded them",
    )
    args = parser.parse_args()
    amd = audit_runtime(args.amd_root, "amd")
    nvidia = audit_runtime(args.nvidia_root, "nvidia", args.allow_unbound_engine)
    direct = json.loads(args.direct_metrics.read_text()) if args.direct_metrics else {}
    resources = json.loads(args.resource_audit.read_text()) if args.resource_audit else None
    output = compare(amd, nvidia, direct, args.allow_unbound_engine, args.reference_pair, resources)
    output["resource_audit_sha256"] = sha256(args.resource_audit) if args.resource_audit else None
    output["manifest_sha256"] = {
        runtime: sha256(root / runtime / "e2e-manifest.json")
        for runtime, root in (("amd", args.amd_root), ("nvidia", args.nvidia_root))
    }
    write_json(args.output, output)
    lines = [
        "# Message-probe sustained comparison",
        "",
        output["hardware"],
        "",
        "| Cell | AMD FPS | NVIDIA FPS | Ratio | AMD p99 µs | NVIDIA p99 µs | Latency gate | Zero-copy gate |",
        "|---|---:|---:|---:|---:|---:|---|---|",
    ]
    for cell in output["cells"]:
        fields = [
            cell["cell"],
            cell["amd"]["throughput"].get("pipeline_fps"),
            cell["nvidia"]["throughput"].get("pipeline_fps"),
            cell["pipeline_fps_ratio"],
            cell["amd"]["latency"].get("pipeline_latency_p99_us"),
            cell["nvidia"]["latency"].get("pipeline_latency_p99_us"),
            cell["gates"]["pipeline_latency_p99"]["status"],
            cell["gates"]["zero_copy_ratio"]["status"],
        ]
        lines.append("| " + " | ".join(str(v) for v in fields) + " |")
    lines.extend(
        [
            "",
            "Acceptance: **"
            + output["acceptance"]
            + "** on "
            + output["acceptance_hardware"]
            + ". Resource audit: **"
            + output["resource_audit"]
            + "**.",
            "",
            "NVIDIA engine binding to the pinned ONNX: **"
            + output["nvidia_engine_binding"]
            + "**.",
            "",
            "Errors: " + json.dumps(output["errors"]),
            "",
        ]
    )
    args.output.with_suffix(".md").write_text("\n".join(lines))
    print(args.output, output["acceptance"], output["acceptance_hardware"], output["errors"])
    raise SystemExit(exit_status(output))


if __name__ == "__main__":
    main()
