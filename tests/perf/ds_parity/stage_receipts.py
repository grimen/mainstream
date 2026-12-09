#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Reconcile finite-source EOS diagnostics; no FPS threshold or rate substitution."""

import argparse
import json
import re
from pathlib import Path

STAGES = ("source", "decode", "convert", "mux", "infer", "sink")


def uint(value):
    return isinstance(value, int) and not isinstance(value, bool) and value >= 0


def validate_receipts(text, sources, frames_per_source, capacity, runtime):
    errors = []
    if (
        runtime not in ("amd", "nvidia")
        or not all(uint(v) and v > 0 for v in (sources, frames_per_source, capacity))
        or sources > 16
        or capacity > 16
    ):
        return dict(valid=False, failures=["invalid_expected_scope"])
    prefix = "STAGE_RECEIPTS "
    rows = [line[len(prefix) :] for line in text.splitlines() if line.startswith(prefix)]
    try:
        row = json.loads(rows[0]) if len(rows) == 1 else {}
    except (ValueError, TypeError):
        row = {}
    if not isinstance(row, dict):
        row = {}
    if (
        row.get("status") != "complete"
        or row.get("eos") is not True
        or not uint(row.get("errors"))
        or row["errors"] != 0
    ):
        errors.append("incomplete_or_observation_error")
    if (
        not uint(row.get("sources"))
        or not uint(row.get("capacity"))
        or row["sources"] != sources
        or row["capacity"] != capacity
    ):
        errors.append("scope_mismatch")
    for field in ("objects", "payloads"):
        if not uint(row.get(field)) or row[field] <= 0:
            errors.append("missing_" + field)
    stages = row.get("stages")
    if not isinstance(stages, dict) or set(stages) != set(STAGES):
        stages = {}
        errors.append("stage_set")
    histograms = {}
    for name in STAGES:
        stage = stages.get(name)
        if not isinstance(stage, dict):
            errors.append(name + "_missing")
            continue
        buffers, frames = stage.get("buffers"), stage.get("frames")
        counts, histogram = stage.get("per_source"), stage.get("batch_histogram")
        if (
            not uint(buffers)
            or buffers <= 0
            or not uint(frames)
            or frames != sources * frames_per_source
            or not isinstance(counts, list)
            or not all(uint(v) for v in counts)
            or counts != [frames_per_source] * sources
        ):
            errors.append(name + "_frames")
        if (
            not isinstance(histogram, list)
            or len(histogram) != 16
            or not all(uint(v) for v in histogram)
        ):
            errors.append(name + "_histogram")
            continue
        if (
            sum(histogram) != buffers
            or sum(size * count for size, count in enumerate(histogram, 1)) != frames
        ):
            errors.append(name + "_batch_conservation")
        if name in STAGES[:3] and (buffers != frames or histogram[1:] != [0] * 15):
            errors.append(name + "_nonframe_buffer")
        histograms[name] = histogram
    if any(histograms.get(name) != histograms.get("mux") for name in ("infer", "sink")):
        errors.append("batch_layout_changed")
    expected_calls = sum(
        ((size + capacity - 1) // capacity) * count
        for size, count in enumerate(histograms.get("mux", []), 1)
    )
    if (
        expected_calls <= 0
        or not uint(row.get("expected_provider_calls"))
        or row["expected_provider_calls"] != expected_calls
    ):
        errors.append("expected_chunk_calls")
    primary = [
        {key: int(value) for key, value in re.findall(r"([a-z]+)=(\d+)", line)}
        for line in text.splitlines()
        if line.startswith("mainstream-nvinfer-primary:")
    ]
    actual_calls = None
    if runtime == "amd":
        if not primary or any(
            p.get("batch") != capacity
            or p.get("failures") != 0
            or not uint(p.get("calls"))
            or not uint(p.get("samples"))
            for p in primary
        ):
            errors.append("primary_scope_or_failure")
        actual_calls = sum(p.get("calls", 0) for p in primary)
        if (
            actual_calls != expected_calls
            or sum(p.get("samples", 0) for p in primary) != sources * frames_per_source
        ):
            errors.append("primary_chunk_conservation")
    return dict(
        valid=not errors,
        failures=sorted(set(errors)),
        result=row,
        provider_calls=actual_calls,
        expected_provider_calls=expected_calls,
    )


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--log", type=Path, required=True)
    p.add_argument("--runtime", choices=("amd", "nvidia"), required=True)
    p.add_argument("--sources", type=int, required=True)
    p.add_argument("--frames-per-source", type=int, required=True)
    p.add_argument("--capacity", type=int, required=True)
    p.add_argument("--output", type=Path, required=True)
    a = p.parse_args()
    result = validate_receipts(
        a.log.read_text(errors="replace"), a.sources, a.frames_per_source, a.capacity, a.runtime
    )
    a.output.write_text(json.dumps(result, indent=2) + "\n")
    raise SystemExit(not result["valid"])


if __name__ == "__main__":
    main()
