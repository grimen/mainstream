# SPDX-License-Identifier: Apache-2.0
import re
import statistics

REQUIRED_CELLS = (
    "n1_b1_tracker0",
    "n4_b4_tracker0",
    "n8_b8_tracker0",
    "n4_b4_tracker1",
    "n16_b16_tracker0",
)
MAX_ZERO_GAP_SECONDS = 30

PERF_NUMBER = re.compile(r"(\d+(?:\.\d+)?)\s+\(\d+(?:\.\d+)?\)")
STATS_PATTERN = re.compile(
    r"mainstream-app: sources=\d+ sinks=\d+ buffers=(\d+) batch-meta=(\d+) "
    r"gpu0-mux=(\d+) host-mux=(\d+) gpu0-infer-in=(\d+) host-infer-in=(\d+) "
    r"gpu0-hip-compose=(\d+) va-direct-import=(\d+) va-host-bridge=(\d+)"
)
FATAL_PATTERNS = {
    "dummy_passthrough": re.compile(r"dummy passthrough", re.I),
    "fp32_fallback": re.compile(r"FP16 compile failed|retrying FP32", re.I),
    "pipeline_error": re.compile(
        r"ERROR from element|Failed to parse bboxes|Could not find output coverage", re.I
    ),
}


def parse_perf_text(text, sources, discard_seconds=10, measured_seconds=300):
    samples = []
    for line in text.splitlines():
        if not line.startswith("**PERF:") or "FPS " in line:
            continue
        values = [float(value) for value in PERF_NUMBER.findall(line)]
        if values:
            samples.append(values)
    failures = [name for name, pattern in FATAL_PATTERNS.items() if pattern.search(text)]
    if "App run successful" not in text:
        failures.append("unsuccessful_exit")
    wrong_width = [index + 1 for index, row in enumerate(samples) if len(row) != sources]
    if wrong_width:
        failures.append(f"perf_width_mismatch:{wrong_width[:10]}")
    stable = [row for row in samples[discard_seconds:] if len(row) == sources]
    if not stable:
        failures.append("no_stable_perf_samples")
    if measured_seconds and len(stable) < measured_seconds:
        failures.append("short_measured_window")
    result = {
        "sources": sources,
        "sample_count": len(samples),
        "stable_sample_count": len(stable),
        "failures": failures,
        "valid": not failures,
    }
    stats_match = STATS_PATTERN.search(text)
    if stats_match:
        keys = (
            "buffers",
            "batch_meta",
            "gpu0_mux",
            "host_mux",
            "gpu0_infer",
            "host_infer",
            "hip_compose",
            "va_direct_import",
            "va_host_bridge",
        )
        result["device_stats"] = dict(zip(keys, map(int, stats_match.groups())))
        if result["device_stats"]["host_mux"] or result["device_stats"]["host_infer"]:
            failures.append("host_surface_path")
    if stable:
        for index in range(sources):
            longest = current = 0
            for row in stable:
                current = current + 1 if row[index] <= 0 else 0
                longest = max(longest, current)
            if longest > MAX_ZERO_GAP_SECONDS:
                failures.append(f"source_starvation:{index}")
                break
        aggregate_samples = [sum(row) for row in stable]
        per_source = [statistics.fmean(row[index] for row in stable) for index in range(sources)]
        result.update(
            aggregate_fps=statistics.fmean(aggregate_samples),
            per_source_fps=per_source,
            stable_aggregate_min=min(aggregate_samples),
            stable_aggregate_max=max(aggregate_samples),
            aggregate_samples=aggregate_samples,
        )
        if result["aggregate_fps"] <= 0 or any(fps <= 0 for fps in per_source):
            failures.append("zero_stable_fps")
    result["valid"] = not failures
    return result


def zero_copy_ratio(stats):
    if not stats or not stats.get("buffers"):
        return None
    if stats.get("host_mux") or stats.get("host_infer"):
        return 0.0
    direct = stats.get("va_direct_import", 0)
    total = direct + stats.get("va_host_bridge", 0)
    if not total:
        return None
    return min(1.0, stats["gpu0_infer"] / stats["buffers"], direct / total)


def summarize_runs(runs):
    valid = [run["aggregate_fps"] for run in runs if run["valid"]]
    return {
        "runs": runs,
        "valid_run_count": len(valid),
        "pipeline_fps": statistics.median(valid) if len(valid) == len(runs) == 3 else None,
        "run_fps_min": min(valid) if valid else None,
        "run_fps_max": max(valid) if valid else None,
    }


def evaluate_gates(amd_infer, nvidia_infer, amd_p99, nvidia_p99, zero_copy):
    def ratio_gate(actual, reference, minimum):
        if actual is None or reference is None:
            return {"status": "unmeasured", "actual": actual, "reference": reference}
        ratio = actual / reference
        return {
            "status": "pass" if ratio >= minimum else "fail",
            "actual": actual,
            "reference": reference,
            "ratio": ratio,
            "minimum_ratio": minimum,
        }

    latency = {"status": "unmeasured", "actual": amd_p99, "reference": nvidia_p99}
    if amd_p99 is not None and nvidia_p99 is not None:
        ratio = amd_p99 / nvidia_p99
        latency.update(
            status="pass" if ratio <= 1.5 else "fail",
            ratio=ratio,
            maximum_ratio=1.5,
        )
    return {
        "infer_fps": ratio_gate(amd_infer, nvidia_infer, 0.8),
        "pipeline_latency_p99": latency,
        "zero_copy_ratio": {
            "status": "unmeasured"
            if zero_copy is None
            else "pass"
            if zero_copy >= 0.95
            else "fail",
            "actual": zero_copy,
            "minimum_ratio": 0.95,
        },
    }


def acceptance_verdict(errors, states, engine_binding, pair_confirmed):
    """Name the acceptance state; "parity" needs every condition, not only ratios.

    Parity is measured on a declared AMD/NVIDIA reference pair, which need not
    be the same hardware class, against a reference engine built from the
    pinned model. Passed gates alone leave the verdict at one of the
    "reference_" states. The pair itself is reported next to the verdict.
    """
    if errors or not states or "unmeasured" in states or engine_binding == "mismatch":
        return "incomplete"
    if "fail" in states:
        return "targets_not_met"
    if engine_binding != "bound":
        return "reference_engine_unbound"
    if pair_confirmed is not True:
        return "reference_pair_undeclared"
    return "parity"


def validate_manifest_pair(amd, nvidia):
    errors = []
    for name, manifest in (("amd", amd), ("nvidia", nvidia)):
        if manifest.get("measured_seconds") != 300:
            errors.append(f"{name}_measured_seconds")
        cells = manifest.get("cells", [])
        names = [cell.get("cell") for cell in cells]
        if len(names) != len(REQUIRED_CELLS) or set(names) != set(REQUIRED_CELLS):
            errors.append(f"{name}_required_cells")
        for cell in cells:
            warmup = cell.get("warmup")
            if not warmup or warmup.get("returncode") != 0:
                errors.append(f"{name}_warmup:{cell.get('cell')}")
    if amd.get("model") != nvidia.get("model"):
        errors.append("model_name_mismatch")
    amd_hash = amd.get("environment", {}).get("model_sha256")
    nvidia_hash = nvidia.get("environment", {}).get("model_sha256")
    if not amd_hash or not nvidia_hash:
        errors.append("missing_model_hash")
    elif amd_hash != nvidia_hash:
        errors.append("model_hash_mismatch")
    return errors
