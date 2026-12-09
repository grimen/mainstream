#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Run identical CPU clients against NVIDIA and MainStream in one pinned image."""

import argparse
import hashlib
import json
import os
import platform
import statistics
import subprocess
import time
from pathlib import Path

from evidence import reject_critical_output, vendor_modules
from sampling import (
    FAMILY_BATCH_LIMITS,
    LONG_OBSERVATIONS,
    READ_ONLY_REPEATS,
    fixture_count,
    observation_count,
    operation_count,
)

DRIVERS = [
    ("nvds_meta", "interface_metadata"),
    ("nvds_meta", "interface_audio"),
    ("nvds_inferutils", "interface_inferutils"),
    ("nvds_logger", "interface_logger"),
    ("nvdsgst_meta", "interface_gstmeta"),
    ("gstnvdsseimeta", "interface_sei"),
    ("nvds_yml_parser", "interface_yaml"),
    ("gst_helper", "interface_helper"),
    ("gst_helper", "interface_eventquery"),
    ("gst_helper", "interface_extra_query"),
    ("gst_helper", "interface_update_query"),
    ("gst_helper", "interface_caps_event"),
    ("gst_helper", "interface_pool"),
    ("gst_helper", "interface_extension"),
    ("gst_helper", "interface_reload"),
    ("gst_helper", "interface_control"),
    ("nvbufsurface", "interface_surface"),
    ("nvmot_iou", "interface_iou"),
    ("nvmot_nvdcf", "interface_nvdcf_query"),
    ("nvbufsurftransform", "interface_session"),
]
DS = Path("/opt/nvidia/deepstream/deepstream")


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def validate_selection(requested, known):
    unknown = set(requested) - set(known)
    if unknown:
        raise ValueError("unknown interface selection: " + ", ".join(sorted(unknown)))


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--repo", required=True, type=Path)
    p.add_argument("--artifacts", required=True, type=Path)
    p.add_argument("--output", required=True, type=Path)
    p.add_argument("--image-id", required=True)
    p.add_argument("--repetitions", type=int, default=11)
    p.add_argument("--batch", type=int, default=256)
    p.add_argument("--cpu", type=int)
    p.add_argument(
        "--only",
        action="append",
        default=[],
        help="qualified interface; omitted entries remain unmeasured",
    )
    args = p.parse_args()
    if args.repetitions < 11 or not 1 <= args.batch <= 4096:
        p.error("at least 11 repetitions and batch 1..4096 required")
    if (
        args.output.exists()
        or os.environ.get("LD_PRELOAD")
        or os.environ.get("MAINSTREAM_TRACE_FILE")
    ):
        p.error("use fresh output and no preloads/tracing")
    allowed = os.sched_getaffinity(0)
    cpu = min(allowed) if args.cpu is None else args.cpu
    if cpu not in allowed:
        p.error("CPU outside allowed affinity")
    os.sched_setaffinity(0, {cpu})
    src = args.repo / "tests/perf/interface_regression"
    validate_selection(
        args.only, {i["id"] for i in json.loads((src / "inventory.json").read_text())["interfaces"]}
    )
    workload_paths = sorted(
        path for path in src.iterdir() if path.suffix in (".c", ".cpp", ".h", ".py", ".json", ".sh")
    )
    workloads = {path.name: digest(path) for path in workload_paths}
    source_closure = json.loads((args.artifacts / "source-manifest.json").read_text())
    for name, value in source_closure.items():
        if digest(args.repo / name) != value:
            raise ValueError("built source changed: " + name)
    workloads.update(source_closure)
    clients = {name: digest(args.artifacts / "reference" / name) for _, name in DRIVERS}
    if clients != {name: digest(args.artifacts / "candidate" / name) for _, name in DRIVERS}:
        raise ValueError("reference and candidate clients differ")

    def library_path(variant, family, driver):
        root = DS / "lib" if variant == "reference" else args.artifacts / "candidate"
        if driver == "interface_pool" and variant == "reference":
            return root / "libnvdsbufferpool.so"
        if driver in ("interface_reload", "interface_control"):
            return root / "libnvdsgst_customhelper.so"
        if family in ("nvmot_iou", "nvmot_nvdcf"):
            return root / (
                "libnvds_nvmultiobjecttracker.so"
                if variant == "reference"
                else ("iou" if family == "nvmot_iou" else "nvdcf")
                + "/libnvds_nvmultiobjecttracker.so"
            )
        return root / ("lib" + ("nvdsgst_helper" if family == "gst_helper" else family) + ".so")

    libs = {
        variant: {driver: digest(library_path(variant, name, driver)) for name, driver in DRIVERS}
        for variant in ("reference", "candidate")
    }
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
    governor = Path(f"/sys/devices/system/cpu/cpu{cpu}/cpufreq/scaling_governor")
    controls = dict(
        image=args.image_id,
        cpu=cpu,
        compiler_client=subprocess.check_output(["cc", "--version"], text=True).splitlines()[0],
        compiler_flags="-D_GNU_SOURCE -std=gnu11 -O2 -g -fPIC -UNDEBUG -fno-instrument-functions -include stdbool.h",
        compiler_cpp=subprocess.check_output(["c++", "--version"], text=True).splitlines()[0],
        compiler_cpp_flags="-D_GNU_SOURCE -std=c++17 -O2 -g -fPIC -UNDEBUG -fno-instrument-functions",
        batch=args.batch,
        family_batch_limits=FAMILY_BATCH_LIMITS,
        operation_repeats=READ_ONLY_REPEATS,
        selection=sorted(args.only),
        repetitions=args.repetitions,
        observation_repetitions=LONG_OBSERVATIONS,
        warmups=3,
        yaml_fixture_variant="extended" if os.environ.get("PERF_YAML_EXTENDED") else "common",
        cpu_warmup_ns=250000000,
        clients=clients,
        dependencies=subprocess.check_output(
            ["pkg-config", "--modversion", "glib-2.0", "gstreamer-1.0"], text=True
        ).splitlines(),
        governor=governor.read_text().strip() if governor.exists() else "unavailable",
        instrumentation="off",
        glib_criticals="fatal",
        profile="small populated contexts; recycled metadata pool entry; 250ms CPU warm-up and timer calibration",
        runtime="nvidia",
        workload_memory="timed calls use host metadata/SYSTEM buffers; NvDCF query context setup may use the device outside timing",
        gpu_identity=subprocess.check_output(
            ["nvidia-smi", "--query-gpu=uuid,name,driver_version", "--format=csv,noheader"],
            text=True,
        ).splitlines(),
    )
    records = {
        variant: dict(
            schema=1,
            host=host,
            controls=controls,
            workloads=workloads,
            provenance=dict(
                implementation="NVIDIA DeepStream 9.1" if variant == "reference" else "MainStream",
                libraries=libs[variant],
                modules={},
                module_root=str(
                    DS / "lib" if variant == "reference" else args.artifacts / "candidate"
                ),
            ),
            interfaces={},
            started_unix=time.time(),
        )
        for variant in ("reference", "candidate")
    }
    args.output.mkdir(parents=True)

    def save():
        for variant, data in records.items():
            (args.output / (variant + ".json")).write_text(json.dumps(data, indent=2) + "\n")

    for library, driver in DRIVERS:
        envs = {
            v: dict(
                os.environ,
                G_DEBUG="fatal-criticals",
                # Candidate processes search only MainStream builds; NVIDIA and
                # CUDA directories are on the reference path alone.
                LD_LIBRARY_PATH=(
                    str(args.artifacts / v / ("iou" if library == "nvmot_iou" else "nvdcf")) + ":"
                    if library in ("nvmot_iou", "nvmot_nvdcf") and v == "candidate"
                    else ""
                )
                + str(args.artifacts / v)
                + ("" if v == "candidate" else ":" + str(DS / "lib") + ":/usr/local/cuda/lib64"),
                INTERFACE_PERF_REPORT_MODULES="1" if v == "candidate" else "0",
                NVDS_ENABLE_LATENCY_MEASUREMENT="1",
                NVDS_ENABLE_COMPONENT_LATENCY_MEASUREMENT="1",
                NVDS_LATENCY_MEASUREMENT_SILENT="1",
                INTERFACE_PERF_SYSLOG_RECEIVER="1",
                LC_ALL="C",
                GST_PLUGIN_PATH="",
                GST_PLUGIN_SYSTEM_PATH="",
            )
            for v in records
        }
        names = subprocess.check_output(
            [str(args.artifacts / "reference" / driver), "--list"], env=envs["reference"], text=True
        ).splitlines()
        for name in names:
            if args.only and library + "::" + name not in args.only:
                continue
            samples = {v: [] for v in records}
            attempts = {v: [] for v in records}
            errors = {v: [] for v in records}
            repetitions = observation_count(library + "::" + name, args.repetitions)
            batch = fixture_count(library + "::" + name, args.batch)
            for run in range(-3, repetitions):
                for variant in (
                    ("reference", "candidate") if run % 2 else ("candidate", "reference")
                ):
                    log = args.output / f"{library}-{name}-{variant}-{run}.log"
                    try:
                        done = subprocess.run(
                            [str(args.artifacts / variant / driver), name, str(batch)],
                            env=envs[variant],
                            capture_output=True,
                            text=True,
                            timeout=60,
                        )
                        log.write_text(done.stdout + "\nSTDERR\n" + done.stderr)
                        attempts[variant].append(
                            dict(
                                run=run,
                                returncode=done.returncode,
                                log=log.name,
                                log_sha256=digest(log),
                            )
                        )
                        if done.returncode:
                            raise ValueError(f"exit {done.returncode}")
                        reject_critical_output(done.stdout + "\n" + done.stderr)
                        line = next(
                            line
                            for line in reversed(done.stdout.splitlines())
                            if line.startswith("BENCHMARK_JSON ")
                        )
                        data = json.loads(line[len("BENCHMARK_JSON ") :])
                        if (
                            data["valid"] is not True
                            or data["operations"] != operation_count(library + "::" + name, batch)
                            or data["elapsed_ns"] <= 0
                        ):
                            raise ValueError("invalid observation")
                        expected_module_root = (
                            DS / "lib" if variant == "reference" else args.artifacts / "candidate"
                        )
                        if ".." in Path(data.get("module", "")).parts or not Path(
                            data.get("module", "")
                        ).is_relative_to(expected_module_root):
                            raise ValueError(f"wrong implementation binding: {data.get('module')}")
                        if variant == "candidate":
                            # Setup and teardown helpers count too, not just the
                            # timed symbol: no NVIDIA library may be loaded.
                            loaded = data.get("loaded_modules")
                            if not isinstance(loaded, list):
                                raise ValueError("candidate did not report its loaded modules")
                            vendor = vendor_modules(loaded, expected_module_root)
                            if vendor:
                                raise ValueError(
                                    "candidate loaded vendor libraries: " + str(vendor)
                                )
                        module = data["module"]
                        module_hash = digest(Path(module))
                        previous = records[variant]["provenance"]["modules"].setdefault(
                            module, module_hash
                        )
                        if previous != module_hash:
                            raise ValueError("loaded module changed")
                        if run >= 0:
                            samples[variant].append(
                                dict(**data, log=log.name, log_sha256=digest(log))
                            )
                    except (ValueError, StopIteration, subprocess.TimeoutExpired) as exc:
                        if isinstance(exc, subprocess.TimeoutExpired):

                            def as_bytes(value):
                                return value.encode() if isinstance(value, str) else value or b""

                            log.write_bytes(
                                as_bytes(exc.stdout) + b"\nSTDERR\n" + as_bytes(exc.stderr)
                            )
                            attempts[variant].append(
                                dict(run=run, returncode=None, log=log.name, log_sha256=digest(log))
                            )
                        errors[variant].append(str(exc) + " [" + log.name + "]")
                # Output digests are recorded per sample and only reported by the
                # gate; NVIDIA output never marks the candidate invalid.
                if any(errors.values()):
                    break
            for variant in records:
                rows = samples[variant]
                calls = sum(r["operations"] for r in rows)
                means = [r["elapsed_ns"] / r["operations"] for r in rows]
                records[variant]["interfaces"][library + "::" + name] = dict(
                    valid=not errors[variant] and len(rows) == repetitions,
                    errors=errors[variant],
                    repetitions=len(rows),
                    calls=calls,
                    mean_ns=sum(r["elapsed_ns"] for r in rows) / calls if calls else None,
                    coefficient_of_variation=statistics.stdev(means) / statistics.mean(means)
                    if len(means) > 1
                    else None,
                    samples=rows,
                    attempts=attempts[variant],
                )
            save()
            print(
                library,
                name,
                {v: records[v]["interfaces"][library + "::" + name]["mean_ns"] for v in records},
                errors,
                flush=True,
            )
    final_workloads = {path.name: digest(path) for path in workload_paths}
    final_workloads.update({name: digest(args.repo / name) for name in source_closure})
    # Explicit checks: they must survive python3 -O.
    if workloads != final_workloads:
        raise ValueError("workload or compiled source changed")
    for variant in records:
        if clients != {name: digest(args.artifacts / variant / name) for _, name in DRIVERS}:
            raise ValueError("client changed")
        if libs[variant] != {
            driver: digest(library_path(variant, name, driver)) for name, driver in DRIVERS
        }:
            raise ValueError("implementation changed")
        records[variant]["finished_unix"] = time.time()
    save()


if __name__ == "__main__":
    main()
