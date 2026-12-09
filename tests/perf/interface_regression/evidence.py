# SPDX-License-Identifier: Apache-2.0
"""Validate summaries against immutable, implementation-bound raw observations."""

import hashlib
import json
import math
import posixpath
import re
from pathlib import Path

from sampling import fixture_count, observation_count, operation_count


def positive(value):
    return type(value) in (int, float) and math.isfinite(value) and value > 0


# NVIDIA install roots and library name prefixes a MainStream process must not
# load from outside its own library directory.
VENDOR_ROOTS = ("/opt/nvidia", "/usr/local/cuda")
VENDOR_PREFIXES = (
    "libcuda.",
    "libcudart",
    "libnvidia-",
    "libnvds",
    "libgstnvds",
    "libnvbufsurf",
    "libnvrm",
)


def vendor_modules(modules, candidate_root):
    """Loaded modules that would make a candidate run use NVIDIA code."""
    found = []
    for module in modules:
        path = Path(posixpath.normpath(module))
        if not path.is_absolute() or path.is_relative_to(candidate_root):
            continue
        if any(path.is_relative_to(root) for root in VENDOR_ROOTS) or path.name.startswith(
            VENDOR_PREFIXES
        ):
            found.append(module)
    return found


def reject_critical_output(text):
    if "-CRITICAL **" in text:
        raise ValueError("critical runtime assertion")


def audit_record(path, implementation):
    path = Path(path)
    record = json.loads(path.read_text())
    provenance = record.get("provenance", {})
    if provenance.get("implementation") != implementation:
        raise ValueError("unexpected implementation for " + str(path))
    if not record.get("finished_unix"):
        raise ValueError("unfinished collection")
    controls = record.get("controls", {})
    if (
        controls.get("instrumentation") != "off"
        or controls.get("repetitions", 0) < 11
        or controls.get("warmups", 0) < 3
        or not 1 <= controls.get("batch", 0) <= 4096
        or not re.fullmatch(r"sha256:[0-9a-f]{64}", controls.get("image", ""))
    ):
        raise ValueError("invalid measurement controls")
    for closure in (record.get("workloads"), controls.get("clients"), provenance.get("libraries")):
        if not closure or any(not re.fullmatch(r"[0-9a-f]{64}", v) for v in closure.values()):
            raise ValueError("missing or malformed source/client/library hashes")
    module_root = Path(posixpath.normpath(provenance.get("module_root", "")))
    if not module_root.is_absolute():
        raise ValueError("missing implementation binding root")
    for name, row in record.get("interfaces", {}).items():
        attempts = row.get("attempts", [])
        for attempt in attempts:
            name_log = attempt.get("log", "")
            log = path.parent / name_log
            if (
                not name_log
                or Path(name_log).name != name_log
                or not log.is_file()
                or hashlib.sha256(log.read_bytes()).hexdigest() != attempt.get("log_sha256")
            ):
                raise ValueError(name + ": attempt log digest mismatch")
            if row.get("valid") and controls.get("glib_criticals") == "fatal":
                reject_critical_output(log.read_text())
        if row.get("valid") is True:
            expected = observation_count(
                name, controls["repetitions"], controls.get("observation_repetitions", {})
            )
            expected_runs = set(range(-controls["warmups"], expected))
            if (
                len(attempts) != len(expected_runs)
                or {a.get("run") for a in attempts} != expected_runs
                or any(a.get("returncode") != 0 for a in attempts)
            ):
                raise ValueError(name + ": attempt coverage lacks successful warmup/measured runs")
        samples = row.get("samples", [])
        if row.get("repetitions") != len(samples):
            raise ValueError(name + ": repetition count differs from raw samples")
        calls, elapsed = 0, 0
        logs = set()
        for sample in samples:
            log_name = sample.get("log", "")
            if not log_name or Path(log_name).name != log_name or log_name in logs:
                raise ValueError(name + ": duplicate or unsafe log name")
            logs.add(log_name)
            log = path.parent / log_name
            if not log.is_file() or hashlib.sha256(log.read_bytes()).hexdigest() != sample.get(
                "log_sha256"
            ):
                raise ValueError(name + ": log digest mismatch")
            lines = log.read_text().split("\nSTDERR\n", 1)[0].splitlines()
            observations = [
                json.loads(line[len("BENCHMARK_JSON ") :])
                for line in lines
                if line.startswith("BENCHMARK_JSON ")
            ]
            if len(observations) != 1 or observations[0] != {
                k: v for k, v in sample.items() if k not in ("log", "log_sha256")
            }:
                raise ValueError(name + ": recorded observation differs from parsed log")
            raw = observations[0]
            if (
                raw.get("valid") is not True
                or raw.get("operations")
                != operation_count(
                    name,
                    fixture_count(name, controls["batch"], controls.get("family_batch_limits", {})),
                    controls.get("operation_repeats", {}),
                )
                or not positive(raw.get("elapsed_ns"))
            ):
                raise ValueError(name + ": invalid raw observation")
            timer = [raw.get(k) for k in ("raw_elapsed_ns", "timer_pairs", "timer_overhead_ns")]
            if any(v is not None for v in timer) and (
                any(type(v) is not int or v < 0 for v in timer)
                or timer[0] - timer[1] * timer[2] != raw["elapsed_ns"]
            ):
                raise ValueError(name + ": timer overhead correction differs from raw window")
            if implementation == "MainStream":
                modules = raw.get("loaded_modules")
                if not isinstance(modules, list) or not all(isinstance(m, str) for m in modules):
                    raise ValueError(name + ": candidate did not report its loaded modules")
                if vendor_modules(modules, module_root):
                    raise ValueError(name + ": candidate loaded vendor libraries")
            # The warm-up is recorded, never subtracted. A serial client must
            # also carry the clock-pair calibration checked above, because the
            # gate compares the two sides' calibrations.
            if controls.get("cpu_warmup_ns") and (
                type(raw.get("cpu_warmup_ns")) is not int
                or raw["cpu_warmup_ns"] < controls["cpu_warmup_ns"]
                or type(raw.get("serial")) is not bool
                or (raw["serial"] and not positive(raw.get("timer_overhead_ns")))
            ):
                raise ValueError(name + ": missing CPU warm-up/calibration")
            if raw.get("symbol") != name.split("::", 1)[1]:
                raise ValueError(name + ": wrong workload symbol")
            module = Path(posixpath.normpath(raw.get("module", "")))
            if not module.is_absolute() or not module.is_relative_to(module_root):
                raise ValueError(name + ": wrong implementation binding")
            calls += raw["operations"]
            elapsed += raw["elapsed_ns"]
        if row.get("calls") != calls:
            raise ValueError(name + ": call count differs from raw samples")
        mean = elapsed / calls if calls else None
        if mean is None:
            if row.get("mean_ns") is not None:
                raise ValueError(name + ": mean without samples")
        elif not positive(row.get("mean_ns")) or not math.isclose(
            mean, row["mean_ns"], rel_tol=1e-12
        ):
            raise ValueError(name + ": mean differs from raw observations")
        if row.get("valid") is True and (row.get("errors") or len(samples) != expected):
            raise ValueError(name + ": invalid successful collection")
    return record


def verify_source_snapshot(record, root):
    root = Path(root)
    for name, expected in record["workloads"].items():
        relative = Path(name)
        if relative.is_absolute() or ".." in relative.parts:
            raise ValueError("unsafe source path: " + name)
        path = (
            root / relative
            if len(relative.parts) > 1
            else root / "tests/perf/interface_regression" / relative
        )
        if not path.is_file() or hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            raise ValueError("source changed since collection: " + name)
