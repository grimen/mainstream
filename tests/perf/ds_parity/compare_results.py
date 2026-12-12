#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
import argparse
import hashlib
import json
import statistics
from pathlib import Path

from acceptance import (
    acceptance_verdict,
    evaluate_gates,
    parse_perf_text,
    summarize_runs,
    validate_manifest_pair,
    zero_copy_ratio,
)
from engine_binding import audit as audit_engine_binding
from engine_binding import combine
from environment import hardware_reference
from run_benchmark import COPY_CONTROLS


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def audit_warmup(root, runtime, entry, warmup_seconds):
    """Re-hash and re-parse a cell's warm-up log; a clean exit proves too little.

    An FP32 fallback or a pipeline error can end with exit status zero, and the
    measured runs then reuse whatever the warm-up left behind.
    """
    warmup = entry.get("warmup")
    if not isinstance(warmup, dict):
        return {"failures": ["missing_warmup"], "log_sha256": None}
    failures = []
    if warmup.get("returncode") != 0:
        failures.append("nonzero_exit")
    log_path = root / runtime / entry["cell"] / "run0.log"
    if not log_path.is_file():
        return {"failures": [*failures, "missing_log"], "log_sha256": None}
    digest = sha256(log_path)
    if not warmup.get("log_sha256"):
        failures.append("log_hash_unrecorded")
    elif warmup["log_sha256"] != digest:
        failures.append("log_hash_mismatch")
    parsed = parse_perf_text(
        log_path.read_text(errors="replace"),
        entry["sources"],
        discard_seconds=10 if warmup_seconds > 10 else 0,
        measured_seconds=0,
    )
    failures.extend(failure for failure in parsed["failures"] if failure not in failures)
    return {"failures": failures, "log_sha256": digest}


def summarize_runtime(root, runtime):
    root = root.resolve()
    manifest = json.loads((root / runtime / "manifest.json").read_text())
    cells = []
    for entry in manifest["cells"]:
        runs = []
        ratios = []
        for run in entry["runs"]:
            index = Path(run["log"]).stem.removeprefix("run")
            log_path = root / runtime / entry["cell"] / Path(run["log"]).name
            if log_path.is_file():
                parsed = parse_perf_text(
                    log_path.read_text(errors="replace"),
                    entry["sources"],
                    discard_seconds=10,
                    measured_seconds=manifest["measured_seconds"],
                )
            else:
                parsed = {
                    "sources": entry["sources"],
                    "sample_count": 0,
                    "stable_sample_count": 0,
                    "failures": ["missing_log"],
                    "valid": False,
                }
            parsed["run"] = int(index)
            parsed["returncode"] = run["returncode"]
            parsed["engine_sha256"] = run.get("engine_sha256")
            parsed["compiled_cache"] = run.get("compiled_cache")
            parsed["log"] = str(log_path)
            parsed["recorded_log_sha256"] = run["log_sha256"]
            parsed["log_sha256"] = sha256(log_path) if log_path.is_file() else None
            if parsed["log_sha256"] != parsed["recorded_log_sha256"]:
                parsed["failures"].append("log_hash_mismatch")
                parsed["valid"] = False
            if run["returncode"] and "nonzero_exit" not in parsed["failures"]:
                parsed["failures"].append("nonzero_exit")
                parsed["valid"] = False
            ratio = zero_copy_ratio(parsed.get("device_stats"))
            parsed["zero_copy_ratio"] = ratio
            if parsed["valid"] and ratio is not None:
                ratios.append(ratio)
            runs.append(parsed)
        summary = summarize_runs(runs)
        summary.update(
            cell=entry["cell"],
            sources=entry["sources"],
            zero_copy_ratio=statistics.median(ratios) if len(ratios) == 3 else None,
        )
        summary["warmup"] = audit_warmup(root, runtime, entry, manifest.get("warmup_seconds", 0))
        metadata_path = root / runtime / entry["cell"] / "metadata-results.json"
        summary["metadata"] = (
            json.loads(metadata_path.read_text()) if metadata_path.is_file() else None
        )
        cells.append(summary)
    return {"manifest": manifest, "cells": cells}


def engine_bindings(root, manifest):
    """Tie each NVIDIA cell's engine to the manifest's pinned ONNX."""
    bindings = {}
    for entry in manifest.get("cells", []):
        digests = {run.get("engine_sha256") for run in entry.get("runs", [])}
        bindings[entry.get("cell")] = audit_engine_binding(
            root,
            entry.get("cell"),
            manifest.get("model"),
            manifest.get("environment", {}).get("model_sha256"),
            next(iter(digests)) if len(digests) == 1 else None,
            entry.get("engine_binding"),
        )
    return bindings


def engine_binding_errors(bindings, direct, allow_unbound):
    """Return the errors and the combined state for pipeline and direct engines."""
    errors = []
    for cell, binding in bindings.items():
        if binding["status"] == "mismatch":
            errors.append(f"nvidia_engine_binding_mismatch:{cell}")
        elif binding["status"] != "bound" and not allow_unbound:
            errors.append(f"nvidia_engine_unbound:{cell}")
    states = [binding["status"] for binding in bindings.values()]
    if direct:
        # Merges written before engine build records existed carry no binding state.
        state = direct.get("_series", {}).get("nvidia_engine_binding", "unbound")
        states.append(state)
        if state == "mismatch":
            errors.append("direct_nvidia_engine_binding_mismatch")
        elif state != "bound" and not allow_unbound:
            errors.append("direct_nvidia_engine_unbound")
    return errors, combine(states)


def series_name(model, reference):
    """Name a series after its model and the GPUs its probes recorded."""

    def slug(names, missing):
        text = "-".join(names) or missing
        return "-".join("".join(c if c.isalnum() else " " for c in text.lower()).split())

    return (
        f"{model}-{slug(reference['nvidia_gpus'], 'unrecorded NVIDIA GPU')}"
        f"-vs-{slug(reference['amd_gpus'], 'unrecorded AMD GPU')}"
    )


def direct_series_errors(manifest, series):
    errors = []
    if series.get("model") != manifest["model"] or series.get("model_sha256") != manifest[
        "environment"
    ].get("model_sha256"):
        errors.append("direct_model_identity_mismatch")
    pipeline_controls = manifest["environment"].get("performance_controls", {})
    direct_controls = series.get("performance_controls", {}).get("amd", {})
    if (pipeline_controls.get("MAINSTREAM_MIGRAPHX_GRAPH") == "1") != (
        direct_controls.get("MAINSTREAM_MIGRAPHX_GRAPH") == "1"
    ):
        errors.append("direct_graph_control_mismatch")
    if any(pipeline_controls.get(name) != direct_controls.get(name) for name in COPY_CONTROLS):
        errors.append("direct_copy_control_mismatch")
    # A recorded unset limit differs from evidence that never recorded it.
    queue_control = "GPU_MAX_HW_QUEUES"
    if (queue_control in pipeline_controls) != (queue_control in direct_controls) or (
        pipeline_controls.get(queue_control) != direct_controls.get(queue_control)
    ):
        errors.append("direct_queue_control_mismatch")
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--amd-root", required=True, type=Path)
    parser.add_argument("--nvidia-root", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--direct-metrics", type=Path)
    parser.add_argument(
        "--allow-unbound-engine",
        action="store_true",
        help="audit evidence recorded before engine build records existed; "
        "the result is marked unbound and cannot be reported as parity",
    )
    parser.add_argument(
        "--reference-pair",
        nargs=2,
        metavar=("AMD_GPU", "NVIDIA_GPU"),
        help="declare the AMD and NVIDIA GPU this comparison is between (not a claim of "
        "equivalent hardware); it holds only when both series recorded them",
    )
    args = parser.parse_args()
    amd = summarize_runtime(args.amd_root, "amd")
    nvidia = summarize_runtime(args.nvidia_root, "nvidia")
    direct = json.loads(args.direct_metrics.read_text()) if args.direct_metrics else {}
    manifest_errors = validate_manifest_pair(amd["manifest"], nvidia["manifest"])
    for runtime, result in (("amd", amd), ("nvidia", nvidia)):
        for cell in result["cells"]:
            if any(not run.get("engine_sha256") for run in cell["runs"]):
                manifest_errors.append(f"{runtime}_missing_engine_hash:{cell['cell']}")
            manifest_errors.extend(
                f"{runtime}_warmup_log:{cell['cell']}:{failure}"
                for failure in cell["warmup"]["failures"]
            )
            if runtime == "amd" and any(not run.get("compiled_cache") for run in cell["runs"]):
                manifest_errors.append(f"amd_unrecorded_compiled_cache:{cell['cell']}")
    direct_errors = (
        direct_series_errors(amd["manifest"], direct.get("_series", {})) if direct else []
    )
    manifest_errors.extend(direct_errors)
    bindings = engine_bindings(args.nvidia_root.resolve(), nvidia["manifest"])
    binding_errors, engine_binding = engine_binding_errors(
        bindings, direct, args.allow_unbound_engine
    )
    manifest_errors.extend(binding_errors)
    reference = hardware_reference(
        amd["manifest"]["environment"], nvidia["manifest"]["environment"], args.reference_pair
    )
    output = {
        "schema": 1,
        "series": series_name(amd["manifest"]["model"], reference),
        "hardware": reference["description"],
        "hardware_reference": reference,
        "acceptance_errors": manifest_errors,
        "nvidia_engine_binding": engine_binding,
        "nvidia_engine_bindings": bindings,
        "amd_environment": amd["manifest"]["environment"],
        "nvidia_environment": nvidia["manifest"]["environment"],
        "direct_series": direct.get("_series", {}),
        "measured_seconds": amd["manifest"]["measured_seconds"],
        "cells": [],
    }
    incomplete = bool(manifest_errors)
    failed = False
    states = []
    for amd_cell in amd["cells"]:
        name = amd_cell["cell"]
        nvidia_cell = next((cell for cell in nvidia["cells"] if cell["cell"] == name), None)
        if not nvidia_cell:
            nvidia_cell = {
                "valid_run_count": 0,
                "pipeline_fps": None,
                "run_fps_min": None,
                "run_fps_max": None,
                "runs": [],
            }
        metrics = direct.get(name, {}) if not direct_errors else {}
        gates = evaluate_gates(
            metrics.get("amd_infer"),
            metrics.get("nvidia_infer"),
            metrics.get("amd_p99"),
            metrics.get("nvidia_p99"),
            amd_cell["zero_copy_ratio"],
        )
        valid = all(
            c["valid_run_count"] == len(c["runs"]) == 3
            and {run["run"] for run in c["runs"]} == {1, 2, 3}
            for c in (amd_cell, nvidia_cell)
        )
        ratio = None
        if amd_cell["pipeline_fps"] and nvidia_cell["pipeline_fps"]:
            ratio = amd_cell["pipeline_fps"] / nvidia_cell["pipeline_fps"]
        cell_result = {
            "cell": name,
            "sources": amd_cell["sources"],
            "amd_pipeline_fps": amd_cell["pipeline_fps"],
            "nvidia_pipeline_fps": nvidia_cell["pipeline_fps"],
            "pipeline_fps_ratio": ratio,
            "amd_run_fps_min": amd_cell["run_fps_min"],
            "amd_run_fps_max": amd_cell["run_fps_max"],
            "nvidia_run_fps_min": nvidia_cell["run_fps_min"],
            "nvidia_run_fps_max": nvidia_cell["run_fps_max"],
            "amd_runs": amd_cell["runs"],
            "nvidia_runs": nvidia_cell["runs"],
            "valid_three_run_pair": valid,
            "gates": gates,
            "metadata_preflight": {
                "amd": amd_cell.get("metadata"),
                "nvidia": nvidia_cell.get("metadata"),
            },
        }
        if not valid or any(gate["status"] == "unmeasured" for gate in gates.values()):
            incomplete = True
        if any(gate["status"] == "fail" for gate in gates.values()):
            failed = True
        states.extend(gate["status"] for gate in gates.values())
        output["cells"].append(cell_result)
        gate_summary = ", ".join(f"{key}:{gate['status']}" for key, gate in gates.items())
        print(
            name,
            f"AMD={amd_cell['pipeline_fps']}",
            f"NVIDIA={nvidia_cell['pipeline_fps']}",
            f"ratio={ratio}",
            f"gates={{{gate_summary}}}",
            f"valid={valid}",
        )
    # Ratios alone are not parity: the verdict also needs a bound engine and a
    # confirmed reference pair, and it is always reported with that pair.
    output["acceptance"] = (
        "incomplete"
        if incomplete
        else acceptance_verdict([], states, engine_binding, reference["pair_confirmed"])
    )
    output["acceptance_hardware"] = reference["description"]
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(output, indent=2) + "\n")
    print(args.output)
    print("acceptance=", output["acceptance"], "on", output["acceptance_hardware"])
    raise SystemExit(1 if failed or incomplete else 0)


if __name__ == "__main__":
    main()
