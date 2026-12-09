#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Supplement lifecycle memory profiles with bounded, long-lived CPU contexts."""

import argparse
import json
import os
import platform
import statistics
import subprocess
import time
from pathlib import Path

from collect_pair import DS, digest
from evidence import audit_record, verify_source_snapshot
from gate import compare
from inventory import generate
from memory_gate import assess_pair, assess_profile, audit_memory_report

ROOT = Path(__file__).resolve().parents[3]
SOURCES = ("steady_metadata.c", "steady_iou.cpp", "steady_memory.py")
CASES = {
    "metadata_batch_reuse": ("nvds_meta", "interface_steady_metadata", "nvds_copy_obj_meta"),
    "iou_process_reuse": ("nvmot_iou", "interface_steady_iou", "NvMOT_Process"),
    "iou_update_reuse": ("nvmot_iou", "interface_steady_iou", "NvMOT_UpdateParams"),
}


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--evidence", required=True, type=Path)
    p.add_argument("--cycles", type=int, default=2048)
    p.add_argument("--inside", action="store_true", help=argparse.SUPPRESS)
    p.add_argument("--image-id", help=argparse.SUPPRESS)
    args = p.parse_args()
    if not 64 <= args.cycles <= 4096:
        p.error("cycles must be 64..4096")
    evidence = args.evidence.resolve()
    if not args.inside:
        image = json.loads((evidence / "IMAGE.json").read_text())["id"]
        command = [
            "docker",
            "run",
            "--rm",
            "--runtime=nvidia",
            "--gpus",
            "all",
            "--network=none",
            "--ulimit",
            "core=0",
            "--hostname",
            "interface-perf",
            "-v",
            f"{ROOT}:/repo:ro",
            "-v",
            f"{evidence}:/evidence",
            "-v",
            "/etc/machine-id:/host-machine-id:ro",
            "--entrypoint",
            "/usr/bin/python3",
            image,
            "/repo/tests/perf/interface_regression/steady_memory.py",
            "--inside",
            "--evidence",
            "/evidence",
            "--image-id",
            image,
            "--cycles",
            str(args.cycles),
        ]
        with (evidence / "steady-memory-collection.log").open("x") as log:
            done = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=False)
        raise SystemExit(done.returncode)
    if os.environ.get("LD_PRELOAD") or os.environ.get("MAINSTREAM_TRACE_FILE"):
        p.error("no preloads or tracing")
    records = {
        v: audit_record(evidence / "samples" / (v + ".json"), label)
        for v, label in (("reference", "NVIDIA DeepStream 9.1"), ("candidate", "MainStream"))
    }
    controls = records["reference"]["controls"]
    if args.image_id != controls["image"]:
        p.error("image differs from CPU evidence")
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
    if any(r["host"] != host for r in records.values()):
        p.error("host differs from CPU evidence")
    os.sched_setaffinity(0, {controls["cpu"]})
    src = ROOT / "tests/perf/interface_regression"
    sources = {str((src / f).relative_to(ROOT)): digest(src / f) for f in SOURCES}

    def verify():
        verify_source_snapshot(dict(workloads=sources), ROOT)
        for record in records.values():
            verify_source_snapshot(record, ROOT)
            for path, value in record["provenance"]["modules"].items():
                if digest(Path(path)) != value:
                    raise ValueError("CPU runtime changed: " + path)

    verify()
    required = {r["id"] for r in generate()["interfaces"] if r["scope"] == "cpu"}
    cpu = compare(records["reference"], records["candidate"], required)
    eligible = {
        r["interface"] for r in cpu["interfaces"] if r["status"] in ("pass", "warn", "fail")
    }
    output = evidence / "steady-memory"
    output.mkdir(exist_ok=False)
    for variant in records:
        (output / "artifacts" / variant).mkdir(parents=True)
    cflags = subprocess.check_output(["pkg-config", "--cflags", "gstreamer-1.0"], text=True).split()
    libs = subprocess.check_output(["pkg-config", "--libs", "gstreamer-1.0"], text=True).split()
    commands = []
    for source, driver, compiler, extra in (
        ("steady_metadata.c", "interface_steady_metadata", "cc", ["-lnvds_meta"]),
        (
            "steady_iou.cpp",
            "interface_steady_iou",
            "c++",
            ["-lnvds_nvmultiobjecttracker", "-L/usr/local/cuda/lib64/stubs", "-lcuda"],
        ),
    ):
        target = output / "artifacts/reference" / driver
        command = [
            compiler,
            "-D_GNU_SOURCE",
            "-std=gnu11" if compiler == "cc" else "-std=c++17",
            "-O2",
            "-g",
            "-fPIC",
            "-UNDEBUG",
            "-fno-instrument-functions",
            "-include",
            "stdbool.h",
            "-I" + str(ROOT / "includes"),
            *cflags,
            str(src / source),
            "-L" + str(DS / "lib"),
            *extra,
            *libs,
            "-Wl,-rpath," + str(DS / "lib"),
            "-o",
            str(target),
        ]
        commands.append(command)
        with (output / (driver + "-build.log")).open("w") as log:
            subprocess.run(command, stdout=log, stderr=subprocess.STDOUT, check=True)
        (output / "artifacts/candidate" / driver).write_bytes(target.read_bytes())
        (output / "artifacts/candidate" / driver).chmod(0o755)
    clients = {
        driver: digest(output / "artifacts/reference" / driver) for _, driver, _ in CASES.values()
    }
    result = dict(
        schema=1,
        scope="bounded_context_reuse_supplement",
        host=host,
        started_unix=time.time(),
        source_verified=True,
        sources=sources,
        clients=clients,
        build_commands=commands,
        controls=dict(
            repetitions=3,
            cycles_per_epoch=args.cycles,
            epochs=10,
            warmup_cycles=256,
            image=args.image_id,
            cpu=controls["cpu"],
        ),
        cpu_evidence={v: digest(evidence / "samples" / (v + ".json")) for v in records},
        interfaces={},
        unmeasured=[],
    )
    for case, (family, driver, symbol) in CASES.items():
        if family + "::" + symbol not in eligible:
            result["unmeasured"].append(case)
            continue
        pair = {v: [] for v in records}
        for trial in range(3):
            for variant in (
                ("candidate", "reference") if trial % 2 == 0 else ("reference", "candidate")
            ):
                root = evidence / "artifacts" / variant
                prefix = root / "iou" if family == "nvmot_iou" else root
                env = dict(
                    os.environ,
                    G_DEBUG="fatal-criticals",
                    LD_LIBRARY_PATH=":".join(
                        map(str, (prefix, root, DS / "lib", "/usr/local/cuda/lib64"))
                    ),
                    GST_PLUGIN_PATH="",
                    GST_PLUGIN_SYSTEM_PATH="",
                    LC_ALL="C",
                )
                client = output / "artifacts" / variant / driver
                if digest(client) != clients[driver]:
                    raise ValueError("steady client changed")
                log = output / f"{case}-{variant}-{trial}.log"
                row = dict(trial=trial)
                try:
                    done = subprocess.run(
                        [str(client), symbol, str(args.cycles), "--memory"],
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
                        raise ValueError("missing or duplicate steady profile")
                    observation = json.loads(lines[0])
                    module = Path(observation.get("module", ""))
                    expected_root = root if variant == "candidate" else DS / "lib"
                    if (
                        observation.get("valid") is not True
                        or observation.get("symbol") != symbol
                        or ".." in module.parts
                        or not module.is_relative_to(expected_root)
                        or digest(module)
                        != records[variant]["provenance"]["modules"].get(str(module))
                        or observation.get("cycles_per_epoch") != args.cycles
                    ):
                        raise ValueError("invalid or differently bound steady workload")
                    row.update(profile=observation, assessment=assess_profile(observation))
                except (ValueError, KeyError, OSError, subprocess.TimeoutExpired) as exc:
                    row.update(assessment=dict(status="invalid", reasons=[str(exc)]))
                    if not log.exists():
                        log.write_text(str(exc))
                row.update(log=log.name, log_sha256=digest(log))
                pair[variant].append(row)
        item = dict(
            status=assess_pair(pair), variants=pair, anchor_interface=family + "::" + symbol
        )
        if all("profile" in r for trials in pair.values() for r in trials):
            footprints = {
                v: {
                    field: statistics.median(r["profile"]["samples"][-1][field] for r in trials)
                    for field in ("heap_bytes", "rss_bytes")
                }
                for v, trials in pair.items()
            }
            item.update(
                final_footprints=footprints,
                candidate_minus_reference={
                    k: footprints["candidate"][k] - footprints["reference"][k]
                    for k in ("heap_bytes", "rss_bytes")
                },
            )
        result["interfaces"][case] = item
        (output / "REPORT.json").write_text(json.dumps(result, indent=2) + "\n")
        print(case, item["status"], flush=True)
    verify()
    for variant in records:
        for driver, value in clients.items():
            if digest(output / "artifacts" / variant / driver) != value:
                raise ValueError("steady client changed")
    result["finished_unix"] = time.time()
    statuses = [r["status"] for r in result["interfaces"].values()]
    result["status"] = (
        "fail"
        if "fail" in statuses
        else "incomplete"
        if result["unmeasured"] or "invalid" in statuses
        else "pass"
    )
    (output / "REPORT.json").write_text(json.dumps(result, indent=2) + "\n")
    audit_memory_report(output)
    raise SystemExit(0 if result["status"] == "pass" else 1)


if __name__ == "__main__":
    main()
