#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Re-read direct-inference evidence before exposing sustained rates to gates."""

import json
import statistics
from pathlib import Path

from direct_metrics import CELLS, provider_metrics, trt_metrics
from engine_binding import audit as audit_engine_binding
from engine_binding import combine
from environment import sha256
from run_e2e import number


def audit_run(root, runtime, cell, run, tag, seconds, graph):
    run = run if isinstance(run, dict) else {}
    directory = Path(root) / runtime / cell
    log = directory / (tag + ".log")
    failures = []
    if not run.get("log_sha256") or sha256(log) != run["log_sha256"]:
        failures.append("log_digest")
    execution = run.get("execution", {})
    if not isinstance(execution, dict):
        execution = {}
    record_path = log.with_suffix(".execution.json")
    try:
        record = json.loads(record_path.read_text())
    except (OSError, ValueError):
        record = {}
    if not isinstance(record, dict):
        record = {}
    if (
        not execution.get("sha256")
        or sha256(record_path) != execution["sha256"]
        or record != execution.get("record")
    ):
        failures.append("execution_digest_or_content")
    if (
        run.get("returncode") != 0
        or record.get("returncode") != 0
        or record.get("timeout") is not False
    ):
        failures.append("execution_failed")
    artifacts = record.get("artifacts_sha256", {})
    if not isinstance(artifacts, dict):
        artifacts = {}
    if (
        record.get("artifacts_unchanged") is not True
        or not artifacts
        or any(not isinstance(digest, str) or len(digest) != 64 for digest in artifacts.values())
    ):
        failures.append("artifact_provenance")
    if runtime == "nvidia":
        if len(artifacts) != 1 or any(
            tuple(Path(name).parts[-3:]) != (runtime, cell, "model.engine") for name in artifacts
        ):
            failures.append("artifact_identity")
    elif (
        len(artifacts) != 2
        or "provider_bench" not in {Path(name).name for name in artifacts}
        or sum(Path(name).suffix == ".onnx" for name in artifacts) != 1
    ):
        failures.append("artifact_identity")
    files = record.get("files_sha256", {})
    if not isinstance(files, dict):
        files = {}
    for suffix in (".log", ".resources.jsonl", ".telemetry.jsonl"):
        path = log.with_suffix(suffix)
        candidates = [
            digest
            for name, digest in files.items()
            if tuple(Path(name).parts[-3:]) == (runtime, cell, path.name)
        ]
        if len(candidates) != 1 or not candidates[0] or sha256(path) != candidates[0]:
            failures.append(
                path.suffixes[-2].lstrip(".") + "_digest"
                if len(path.suffixes) > 1
                else "log_digest"
            )
    try:
        samples = [
            json.loads(line)
            for line in log.with_suffix(".resources.jsonl").read_text().splitlines()
        ]
        if any(sample.get("pid") != record.get("pid") for sample in samples):
            failures.append("resource_pid")
        ticks = [sample.get("monotonic_us") for sample in samples if sample.get("alive")]
        if (
            len(ticks) < seconds
            or not all(number(tick) and tick > 0 for tick in ticks)
            or any(b <= a or b - a > 2500000 for a, b in zip(ticks, ticks[1:]))
            or not number(record.get("wall_seconds"))
            or ticks[-1] - ticks[0] < max(0, seconds - 1, record["wall_seconds"] - 2.5) * 1000000
            or ticks[-1] - ticks[0] > (record["wall_seconds"] + 0.1) * 1000000
        ):
            failures.append("resource_coverage")
    except (OSError, ValueError, TypeError, AttributeError):
        failures.append("resource_coverage")
    if not number(record.get("wall_seconds")) or record["wall_seconds"] < seconds:
        failures.append("execution_window")
    text = log.read_text(errors="replace") if log.is_file() else ""
    batch = int(cell.split("_")[1][1:])
    parsed = (
        provider_metrics(text, batch, seconds, graph)
        if runtime == "amd"
        else trt_metrics(text, batch, seconds)
    )
    failures.extend(parsed["failures"])
    rate = parsed["infer_fps"]
    if (
        not number(run.get("infer_fps"))
        or not number(rate)
        or abs(run["infer_fps"] - rate) > max(1, abs(rate or 0)) * 1e-8
    ):
        failures.append("rate_differs_from_log")
    return {
        "infer_fps": None if failures else rate,
        "failures": sorted(set(failures)),
        "execution_sha256": sha256(record_path),
        "artifacts_sha256": artifacts,
    }


def audit_series(root, runtime, seconds=300, allow_unbound_engine=False):
    path = Path(root) / runtime / "direct-results.json"
    try:
        result = json.loads(path.read_text())
    except (OSError, ValueError):
        return {
            "errors": ["missing_or_invalid_direct_results"],
            "cells": {},
            "sha256": sha256(path),
        }
    if not isinstance(result, dict):
        return {"errors": ["invalid_direct_results"], "cells": {}, "sha256": sha256(path)}
    errors = []
    cells = result.get("cells", [])
    if not isinstance(cells, list) or any(not isinstance(cell, dict) for cell in cells):
        return {"errors": ["invalid_matrix"], "cells": {}, "sha256": sha256(path)}
    if (
        result.get("runtime") != runtime
        or not result.get("harness_unchanged")
        or not result.get("harness_sha256")
    ):
        errors.append("runtime_or_harness_identity")
    if len(cells) != len(CELLS) or {cell.get("cell") for cell in cells} != set(CELLS):
        errors.append("incomplete_or_duplicate_matrix")
    if not result.get("model") or not result.get("model_sha256"):
        errors.append("model_identity")
    duration = result.get("provider_seconds" if runtime == "amd" else "seconds")
    if not number(duration) or duration < seconds:
        errors.append("not_sustained")
    graph = result.get("performance_controls", {}).get("MAINSTREAM_MIGRAPHX_GRAPH") == "1"
    audited = {}
    for cell in cells:
        name = cell.get("cell")
        if name not in CELLS:
            continue
        if runtime == "amd" and name == CELLS[-1]:
            audited[name] = {"infer_fps": None, "failures": ["same_shape_B16_unavailable"]}
            continue
        runs = cell.get("provider_runs" if runtime == "amd" else "runs", [])
        if not isinstance(runs, list):
            runs = []
        warm = cell.get("provider_warmup" if runtime == "amd" else "warmup") or {}
        prefix = "provider" if runtime == "amd" else "direct"
        warm_audit = audit_run(root, runtime, name, warm, prefix + "0", 30, graph)
        run_audits = [
            audit_run(root, runtime, name, run, prefix + str(index), seconds, graph)
            for index, run in enumerate(runs, 1)
        ]
        failures = []
        observed_artifacts = [run["artifacts_sha256"] for run in [warm_audit, *run_audits]]
        if runtime == "nvidia":
            digests = {digest for artifacts in observed_artifacts for digest in artifacts.values()}
            if len(digests) != 1:
                failures.append("engine_identity_changed")
            # A stable engine hash says nothing about which model it was built from.
            binding = audit_engine_binding(
                root,
                name,
                result.get("model"),
                result.get("model_sha256"),
                next(iter(digests)) if len(digests) == 1 else None,
                cell.get("engine_binding"),
            )
            if binding["status"] == "mismatch":
                failures.append("engine_binding_mismatch")
            elif binding["status"] != "bound" and not allow_unbound_engine:
                failures.append("engine_unbound")
        else:
            wrappers = set()
            for artifacts in observed_artifacts:
                by_name = {Path(name).name: digest for name, digest in artifacts.items()}
                if by_name.get(result.get("model")) != result.get("model_sha256"):
                    failures.append("model_artifact_identity")
                wrappers.add(by_name.get("provider_bench"))
            if len(wrappers) != 1 or None in wrappers:
                failures.append("wrapper_identity_changed")
        if len(runs) != 3 or warm_audit["failures"] or any(run["failures"] for run in run_audits):
            failures.append("incomplete_raw_evidence")
        values = [run["infer_fps"] for run in run_audits if number(run["infer_fps"])]
        rate = statistics.median(values) if len(values) == 3 and not failures else None
        if rate is not None and (
            not number(cell.get("infer_fps"))
            or abs(cell["infer_fps"] - rate) > max(1, abs(rate)) * 1e-8
        ):
            failures.append("summary_differs_from_runs")
        audited[name] = {
            "infer_fps": None if errors or failures else rate,
            "failures": failures,
            "warmup": warm_audit,
            "runs": run_audits,
        }
        if runtime == "nvidia":
            audited[name]["engine_binding"] = binding
    return {
        "errors": errors,
        "cells": audited,
        "sha256": sha256(path),
        "seconds": seconds,
        "engine_binding": combine(
            audited.get(name, {}).get("engine_binding", {}).get("status") for name in CELLS
        )
        if runtime == "nvidia"
        else "not_applicable",
    }
