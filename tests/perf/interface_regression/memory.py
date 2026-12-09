#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Measure warmed lifecycle memory only for semantically valid CPU timing cases."""

import argparse
import json
import os
import platform
import statistics
import subprocess
import time
from pathlib import Path

from collect_pair import DRIVERS, DS, digest
from evidence import audit_record, verify_source_snapshot
from gate import compare
from inventory import generate
from memory_gate import assess_pair, assess_profile, audit_memory_report


def lifecycle_cycles(family, requested):
    # Full tracker initialization is costly. Long-lived context profiles separately
    # exercise 20,480 frames; these samples measure complete context lifecycles.
    return min(requested, 64) if family in ("nvmot_iou", "nvmot_nvdcf") else requested


def require_same_host(records, current):
    if any(record.get("host") != current for record in records.values()):
        raise ValueError("memory host differs from CPU evidence")


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--repo", required=True, type=Path)
    p.add_argument("--evidence", required=True, type=Path)
    p.add_argument("--image-id", required=True)
    p.add_argument("--cycles", type=int, default=2048)
    p.add_argument("--repetitions", type=int, default=3)
    args = p.parse_args()
    if not 64 <= args.cycles <= 4096 or args.repetitions < 3:
        p.error("cycles 64..4096 and at least three process repetitions required")
    artifacts = args.evidence / "artifacts"
    output = args.evidence / "memory"
    if output.exists() or os.environ.get("LD_PRELOAD") or os.environ.get("MAINSTREAM_TRACE_FILE"):
        p.error("fresh output and no preloads/tracing required")
    records = {
        v: audit_record(args.evidence / "samples" / (v + ".json"), label)
        for v, label in (("reference", "NVIDIA DeepStream 9.1"), ("candidate", "MainStream"))
    }
    for r in records.values():
        verify_source_snapshot(r, args.repo)
    cpu_fields = {
        line.split(":", 1)[0].strip(): line.split(":", 1)[1].strip()
        for line in Path("/proc/cpuinfo").read_text().split("\n\n")[0].splitlines()
        if ":" in line
        and line.split(":", 1)[0].strip()
        in ("vendor_id", "cpu family", "model", "model name", "stepping", "microcode")
    }
    host = dict(
        machine=platform.machine(),
        kernel=platform.release(),
        cpu=cpu_fields,
        machine_id_sha256=digest(Path("/host-machine-id")),
    )
    require_same_host(records, host)
    controls = records["reference"]["controls"]
    if controls["image"] != args.image_id:
        p.error("memory image differs from CPU reference")
    required = {r["id"] for r in generate()["interfaces"] if r["scope"] == "cpu"}
    cpu = compare(records["reference"], records["candidate"], required)
    eligible = {
        r["interface"] for r in cpu["interfaces"] if r["status"] in ("pass", "warn", "fail")
    }
    if not eligible:
        p.error("no valid paired CPU workloads")
    os.sched_setaffinity(0, {controls["cpu"]})

    def verify_binaries():
        for variant, record in records.items():
            for driver, value in controls["clients"].items():
                if digest(artifacts / variant / driver) != value:
                    raise ValueError("CPU client changed: " + driver)
            for module, value in record["provenance"]["modules"].items():
                if digest(Path(module)) != value:
                    raise ValueError("CPU module changed: " + module)

    verify_binaries()
    output.mkdir()
    result = dict(
        schema=1,
        host=host,
        started_unix=time.time(),
        source_verified=True,
        controls=dict(
            image=args.image_id,
            cpu=controls["cpu"],
            cycles_per_epoch=args.cycles,
            tracker_lifecycle_cycles_per_epoch=min(args.cycles, 64),
            epochs=10,
            warmup_cycles=256,
            repetitions=args.repetitions,
            yaml_fixture_variant=controls.get("yaml_fixture_variant", "common"),
        ),
        cpu_evidence={v: digest(args.evidence / "samples" / (v + ".json")) for v in records},
        interfaces={},
        unmeasured=sorted(required - eligible),
    )
    for family, driver in DRIVERS:
        cycles = lifecycle_cycles(family, args.cycles)
        env0 = dict(
            os.environ,
            LD_LIBRARY_PATH=str(DS / "lib"),
            GST_PLUGIN_PATH="",
            GST_PLUGIN_SYSTEM_PATH="",
        )
        names = subprocess.check_output(
            [str(artifacts / "reference" / driver), "--list"], text=True, env=env0
        ).splitlines()
        for name in names:
            identity = family + "::" + name
            if identity not in eligible:
                continue
            pair = {v: [] for v in records}
            for trial in range(args.repetitions):
                for variant in (
                    ("candidate", "reference") if trial % 2 == 0 else ("reference", "candidate")
                ):
                    root = artifacts / variant
                    prefix = root / ("iou" if family == "nvmot_iou" else "nvdcf")
                    env = dict(
                        os.environ,
                        G_DEBUG="fatal-criticals",
                        LD_LIBRARY_PATH=":".join(
                            map(str, (prefix, root, DS / "lib", "/usr/local/cuda/lib64"))
                        ),
                        GST_PLUGIN_PATH="",
                        GST_PLUGIN_SYSTEM_PATH="",
                        LC_ALL="C",
                        NVDS_ENABLE_LATENCY_MEASUREMENT="1",
                        NVDS_ENABLE_COMPONENT_LATENCY_MEASUREMENT="1",
                        NVDS_LATENCY_MEASUREMENT_SILENT="1",
                        INTERFACE_PERF_SYSLOG_RECEIVER="1",
                        PERF_YAML_EXTENDED="1"
                        if controls.get("yaml_fixture_variant") == "extended"
                        else "",
                    )
                    log = output / f"{family}-{name}-{variant}-{trial}.log"
                    row = dict(trial=trial)
                    try:
                        done = subprocess.run(
                            [str(root / driver), name, str(cycles), "--memory"],
                            env=env,
                            capture_output=True,
                            text=True,
                            timeout=300,
                        )
                        log.write_text(done.stdout + "\nSTDERR\n" + done.stderr)
                        if done.returncode:
                            raise ValueError(f"exit {done.returncode}")
                        lines = [
                            s.removeprefix("MEMORY_JSON ")
                            for s in done.stdout.splitlines()
                            if s.startswith("MEMORY_JSON ")
                        ]
                        if len(lines) != 1:
                            raise ValueError("missing or duplicate memory profile")
                        observation = json.loads(lines[0])
                        module = Path(observation.get("module", ""))
                        expected_root = DS / "lib" if variant == "reference" else root
                        if (
                            observation.get("valid") is not True
                            or observation.get("symbol") != name
                            or ".." in module.parts
                            or not module.is_relative_to(expected_root)
                            or digest(module)
                            != records[variant]["provenance"]["modules"].get(str(module))
                            or observation.get("cycles_per_epoch") != cycles
                        ):
                            raise ValueError("invalid or differently bound memory workload")
                        row.update(profile=observation, assessment=assess_profile(observation))
                    except (ValueError, KeyError, OSError, subprocess.TimeoutExpired) as exc:
                        row.update(assessment=dict(status="invalid", reasons=[str(exc)]))
                        if not log.exists():
                            log.write_text(str(exc))
                    row.update(log=log.name, log_sha256=digest(log))
                    pair[variant].append(row)
                    if driver == "interface_logger" and row["assessment"]["status"] == "invalid":
                        Path("/dev/log").unlink(missing_ok=True)
            status = assess_pair(pair)
            result["interfaces"][identity] = dict(status=status, variants=pair)
            if all("profile" in r for trials in pair.values() for r in trials):
                medians = {
                    v: {
                        field: statistics.median(r["profile"]["samples"][-1][field] for r in trials)
                        for field in ("heap_bytes", "rss_bytes")
                    }
                    for v, trials in pair.items()
                }
                result["interfaces"][identity]["final_footprints"] = medians
                result["interfaces"][identity]["candidate_minus_reference"] = {
                    k: medians["candidate"][k] - medians["reference"][k]
                    for k in ("heap_bytes", "rss_bytes")
                }
            (output / "REPORT.json").write_text(json.dumps(result, indent=2) + "\n")
            print(identity, status, flush=True)
    for record in records.values():
        verify_source_snapshot(record, args.repo)
    verify_binaries()
    result["finished_unix"] = time.time()
    result["unmeasured"] = sorted(required - set(result["interfaces"]))
    result["coverage_complete"] = not result["unmeasured"] and set(result["interfaces"]) == required
    result["status"] = (
        "fail"
        if any(r["status"] == "fail" for r in result["interfaces"].values())
        else "incomplete"
        if not result["coverage_complete"]
        or any(r["status"] == "invalid" for r in result["interfaces"].values())
        else "pass"
    )
    (output / "REPORT.json").write_text(json.dumps(result, indent=2) + "\n")
    audit_memory_report(output)
    raise SystemExit(0 if result["status"] == "pass" else 1)


if __name__ == "__main__":
    main()
