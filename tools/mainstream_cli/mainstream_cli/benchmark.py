# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import hashlib
import math
import os
import platform
import re
import select
import signal
import statistics
import subprocess
import tempfile
import time
from datetime import UTC, datetime
from pathlib import Path

from .project import Project
from .runtime import Runtime, migraphx_library
from .util import CliError, command_text, redact_text, run_command, write_json

_PERF_VALUE = re.compile(r"(\d+(?:\.\d+)?)\s*\((\d+(?:\.\d+)?)\)")


def parse_perf_samples(output: str) -> list[dict[str, list[float]]]:
    samples = []
    for line in output.splitlines():
        if not line.startswith("**PERF:") or "FPS" in line:
            continue
        values = _PERF_VALUE.findall(line)
        if not values:
            continue
        samples.append(
            {
                "current": [float(current) for current, _ in values],
                "average": [float(average) for _, average in values],
            }
        )
    return samples


def median_pipeline_fps(
    samples: list[dict[str, list[float]]], warmup_samples: int = 0
) -> dict[str, object]:
    measured = samples[warmup_samples:]
    if not measured:
        raise ValueError("no complete performance intervals remain after warmup")
    sources = len(measured[0]["current"])
    if sources == 0:
        raise ValueError("performance interval contains no sources")
    measured = [sample for sample in measured if len(sample["current"]) == sources]
    if not measured:
        raise ValueError("no performance interval has a consistent source count")
    per_source = [
        statistics.median(sample["current"][index] for sample in measured)
        for index in range(sources)
    ]
    aggregates = [sum(sample["current"]) for sample in measured]
    return {
        "metric": "pipeline_fps",
        "sample_count": len(measured),
        "per_source": per_source,
        "aggregate": statistics.median(aggregates),
        "intervals": [sample["current"] for sample in measured],
    }


def _set_ini_key(lines: list[str], group: str, key: str, value: str) -> list[str]:
    section = re.compile(r"^\s*\[([^]]+)]\s*$")
    current = None
    key_pattern = re.compile(rf"^(\s*){re.escape(key)}\s*=")
    found = False
    group_start = None
    group_end = len(lines)
    for index, line in enumerate(lines):
        match = section.match(line)
        if match:
            current = match.group(1)
            if current == group:
                group_start = index
            elif group_start is not None and group_end == len(lines):
                group_end = index
        if current == group and key_pattern.match(line):
            indent = key_pattern.match(line).group(1)
            lines[index] = f"{indent}{key}={value}"
            found = True
    if found:
        return lines
    if group_start is not None:
        lines.insert(group_end, f"{key}={value}")
        return lines
    if lines and lines[-1].strip():
        lines.append("")
    lines.extend([f"[{group}]", f"{key}={value}"])
    return lines


def _groups(lines: list[str], prefix: str) -> list[str]:
    found = []
    for line in lines:
        match = re.match(r"^\s*\[([^]]+)]\s*$", line)
        if match and re.fullmatch(rf"{re.escape(prefix)}\d*", match.group(1)):
            found.append(match.group(1))
    return found


def _write_ini_benchmark(source: Path, target: Path, interval_sec: int) -> None:
    lines = source.read_text().splitlines()
    for key, value in (
        ("enable-perf-measurement", "1"),
        ("perf-measurement-interval-sec", str(interval_sec)),
    ):
        lines = _set_ini_key(lines, "application", key, value)
    lines = _set_ini_key(lines, "tests", "file-loop", "1")
    for group in _groups(lines, "sink"):
        lines = _set_ini_key(lines, group, "enable", "1")
        lines = _set_ini_key(lines, group, "type", "1")
        lines = _set_ini_key(lines, group, "sync", "0")
    if not _groups(lines, "sink"):
        lines = _set_ini_key(lines, "sink0", "enable", "1")
        lines = _set_ini_key(lines, "sink0", "type", "1")
        lines = _set_ini_key(lines, "sink0", "sync", "0")
    target.write_text("\n".join(lines) + "\n")


def _yaml_group(line: str) -> str | None:
    match = re.match(r"^([A-Za-z][A-Za-z0-9_-]*):\s*(?:#.*)?$", line)
    return match.group(1) if match else None


def _set_yaml_key(lines: list[str], group: str, key: str, value: str) -> list[str]:
    current = None
    start = None
    end = len(lines)
    pattern = re.compile(rf"^(\s+){re.escape(key)}\s*:")
    found = False
    for index, line in enumerate(lines):
        top = _yaml_group(line)
        if top:
            current = top
            if top == group:
                start = index
            elif start is not None and end == len(lines):
                end = index
        if current == group:
            match = pattern.match(line)
            if match:
                lines[index] = f"{match.group(1)}{key}: {value}"
                found = True
    if found:
        return lines
    if start is not None:
        lines.insert(end, f"  {key}: {value}")
        return lines
    if lines and lines[-1].strip():
        lines.append("")
    lines.extend([f"{group}:", f"  {key}: {value}"])
    return lines


def _write_yaml_benchmark(source: Path, target: Path, interval_sec: int) -> None:
    lines = source.read_text().splitlines()
    for key, value in (
        ("enable-perf-measurement", "1"),
        ("perf-measurement-interval-sec", str(interval_sec)),
    ):
        lines = _set_yaml_key(lines, "application", key, value)
    lines = _set_yaml_key(lines, "tests", "file-loop", "1")
    sinks = [
        group for line in lines if (group := _yaml_group(line)) and re.fullmatch(r"sink\d*", group)
    ]
    for group in sinks:
        lines = _set_yaml_key(lines, group, "enable", "1")
        lines = _set_yaml_key(lines, group, "type", "1")
        lines = _set_yaml_key(lines, group, "sync", "false")
    if not sinks:
        lines = _set_yaml_key(lines, "sink0", "enable", "1")
        lines = _set_yaml_key(lines, "sink0", "type", "1")
        lines = _set_yaml_key(lines, "sink0", "sync", "false")
    target.write_text("\n".join(lines) + "\n")


def write_benchmark_config(source: Path, target: Path, interval_sec: int = 1) -> None:
    if source.suffix.lower() in (".yml", ".yaml"):
        _write_yaml_benchmark(source, target, interval_sec)
    else:
        _write_ini_benchmark(source, target, interval_sec)


def _version(args: list[str], env: dict[str, str]) -> str | None:
    result = run_command(args, env=env, timeout=15)
    return (
        result.stdout.strip().splitlines()[0] if result.returncode == 0 and result.stdout else None
    )


def environment_manifest(runtime: Runtime) -> dict[str, object]:
    env = runtime.environment()
    return {
        "platform": platform.platform(),
        "machine": platform.machine(),
        "python": platform.python_version(),
        "runtime_root": redact_text(str(runtime.root)),
        "runtime_revision": runtime.revision(),
        "gstreamer": _version(["gst-inspect-1.0", "--version"], env),
        "hip": _version(["hipcc", "--version"], env),
        "migraphx_library": migraphx_library(),
        "kfd": Path("/dev/kfd").exists(),
        "render_nodes": sorted(path.name for path in Path("/dev/dri").glob("renderD*")),
    }


def _execute_timed(
    runtime: Runtime,
    config: Path,
    seconds: int,
    *,
    startup_timeout: int = 180,
    stop_timeout: int = 30,
) -> tuple[str, int]:
    args = [str(runtime.app), "-c", str(config)]
    env = runtime.environment()
    env["GST_DEBUG_NO_COLOR"] = "1"
    process = subprocess.Popen(
        args,
        cwd=config.parent,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        start_new_session=True,
    )
    assert process.stdout is not None
    chunks = []
    startup_deadline = time.monotonic() + seconds + startup_timeout
    measurement_deadline = None
    stop_deadline = None
    stop_requested = False
    while True:
        now = time.monotonic()
        if stop_deadline is not None and now >= stop_deadline:
            os.killpg(process.pid, signal.SIGKILL)
            process.wait()
            output = "".join(chunks) + process.stdout.read()
            raise CliError(f"Benchmark did not stop after SIGINT. Output:\n{output[-4000:]}")
        should_stop = measurement_deadline is not None and now >= measurement_deadline
        if not stop_requested and (
            should_stop or (measurement_deadline is None and now >= startup_deadline)
        ):
            stop_requested = True
            process.send_signal(signal.SIGINT)
            stop_deadline = now + stop_timeout
        if process.poll() is not None:
            chunks.append(process.stdout.read())
            break
        ready, _, _ = select.select([process.stdout], [], [], 0.2)
        if not ready:
            continue
        line = process.stdout.readline()
        if not line:
            continue
        chunks.append(line)
        if measurement_deadline is None:
            samples = parse_perf_samples(line)
            if any(sum(sample["current"]) > 0 for sample in samples):
                measurement_deadline = time.monotonic() + seconds
    output = "".join(chunks)
    if not stop_requested and process.returncode != 0:
        raise CliError(f"deepstream-app exited {process.returncode}:\n{output[-4000:]}")
    if stop_requested and process.returncode != 0:
        raise CliError(f"deepstream-app failed while stopping benchmark:\n{output[-4000:]}")
    if "App run failed" in output or "ERROR from element" in output:
        raise CliError(f"Pipeline failed during benchmark:\n{output[-4000:]}")
    return output, process.returncode


def run_benchmark(
    project: Project,
    runtime: Runtime,
    *,
    duration: int = 30,
    warmup: int = 5,
    runs: int = 1,
    interval: int = 1,
    output: Path | None = None,
    release: bool = False,
) -> dict[str, object]:
    if release:
        duration, runs = 300, 3
    if duration <= 0 or warmup < 0 or runs <= 0 or interval <= 0:
        raise CliError(
            "duration, runs, and interval must be positive; warmup cannot be negative", 2
        )
    all_samples = []
    commands = []
    for _ in range(runs):
        fd, temporary = tempfile.mkstemp(
            prefix=".mainstream-benchmark-", suffix=project.config.suffix, dir=project.config.parent
        )
        os.close(fd)
        temp_config = Path(temporary)
        try:
            write_benchmark_config(project.config, temp_config, interval)
            args = [str(runtime.app), "-c", str(temp_config)]
            commands.append(command_text(args))
            text, _ = _execute_timed(
                runtime,
                temp_config,
                warmup + duration,
                startup_timeout=900 if project.template == "detect" else 180,
                stop_timeout=60 if project.template == "detect" else 30,
            )
            if project.template == "detect" and "dummy passthrough" in text:
                raise CliError(
                    "Benchmark used dummy inference; no detection performance was measured."
                )
            samples = parse_perf_samples(text)
            while samples and not any(value > 0 for value in samples[0]["current"]):
                samples.pop(0)
            all_samples.append(samples)
        finally:
            temp_config.unlink(missing_ok=True)
    warmup_samples = math.ceil(warmup / interval)
    try:
        run_summaries = [median_pipeline_fps(samples, warmup_samples) for samples in all_samples]
    except ValueError as exc:
        raise CliError(f"No usable pipeline FPS samples: {exc}") from exc
    aggregates = [summary["aggregate"] for summary in run_summaries]
    report = {
        "schema": "mainstream.benchmark.v1",
        "methodology": "release" if release else "quick",
        "metric": "pipeline_fps",
        "project": project.name,
        "config_sha256": hashlib.sha256(project.config.read_bytes()).hexdigest(),
        "duration_sec": duration,
        "warmup_sec": warmup,
        "interval_sec": interval,
        "runs": runs,
        "sink_mode": "fakesink",
        "aggregate_fps": statistics.median(aggregates),
        "run_results": run_summaries,
        "commands": commands,
        "environment": environment_manifest(runtime),
        "created_at": datetime.now(UTC).isoformat(),
    }
    if output is None:
        stamp = datetime.now(UTC).strftime("%Y%m%dT%H%M%SZ")
        output = project.root / f"benchmark-{stamp}.json"
    write_json(output, report)
    report["output"] = str(output)
    return report
