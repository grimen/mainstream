#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Semantic preflight only. Single calls never establish timing acceptance."""

import argparse
import json
import os
import subprocess
from pathlib import Path

from collect_pair import DRIVERS, DS, digest


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("--artifacts", required=True, type=Path)
    p.add_argument("--output", required=True, type=Path)
    p.add_argument("--yaml-extended", action="store_true")
    p.add_argument(
        "--memory-smoke",
        action="store_true",
        help="exercise lifecycle sampling; no memory acceptance",
    )
    args = p.parse_args()
    args.output.mkdir(parents=True, exist_ok=False)
    clients = {driver: digest(args.artifacts / "reference" / driver) for _, driver in DRIVERS}
    assert clients == {
        driver: digest(args.artifacts / "candidate" / driver) for _, driver in DRIVERS
    }
    provenance = dict(
        timing_acceptance=False,
        memory_acceptance=False,
        memory_smoke=args.memory_smoke,
        clients=clients,
        built_sources=json.loads((args.artifacts / "source-manifest.json").read_text()),
    )
    (args.output / "provenance.json").write_text(json.dumps(provenance, indent=2) + "\n")
    rows = {}
    for family, driver in DRIVERS:
        names = subprocess.check_output(
            [str(args.artifacts / "reference" / driver), "--list"],
            text=True,
            env=dict(
                os.environ,
                LD_LIBRARY_PATH=str(DS / "lib"),
                GST_PLUGIN_PATH="",
                GST_PLUGIN_SYSTEM_PATH="",
            ),
        ).splitlines()
        for name in names:
            row = rows.setdefault(family + "::" + name, {})
            for variant in ("reference", "candidate"):
                root = args.artifacts / variant
                prefix = root / ("iou" if family == "nvmot_iou" else "nvdcf")
                env = dict(
                    os.environ,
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
                )
                env["PERF_YAML_EXTENDED"] = "1" if args.yaml_extended else ""
                log = args.output / f"{family}-{name}-{variant}.log"
                try:
                    r = subprocess.run(
                        [str(root / driver), name, "64", "--memory"]
                        if args.memory_smoke
                        else [str(root / driver), name, "1"],
                        env=env,
                        capture_output=True,
                        text=True,
                        timeout=60,
                    )
                    log.write_text(r.stdout + "\nSTDERR\n" + r.stderr)
                    if r.returncode:
                        raise ValueError(f"exit {r.returncode}")
                    prefix_json = "MEMORY_JSON " if args.memory_smoke else "BENCHMARK_JSON "
                    result = json.loads(
                        next(
                            s.removeprefix(prefix_json)
                            for s in reversed(r.stdout.splitlines())
                            if s.startswith(prefix_json)
                        )
                    )
                    expected = DS / "lib" if variant == "reference" else root
                    module = Path(result["module"])
                    if (
                        not result["valid"]
                        or ".." in module.parts
                        or not module.is_relative_to(expected)
                    ):
                        raise ValueError("invalid output or implementation binding")
                    row[variant] = dict(
                        valid=True,
                        digest=result.get("check_digest"),
                        module=str(module),
                        module_sha256=digest(module),
                    )
                except (ValueError, StopIteration, KeyError, subprocess.TimeoutExpired) as exc:
                    row[variant] = dict(valid=False, error=str(exc))
                row[variant].update(log=log.name, log_sha256=digest(log) if log.exists() else None)
            row["match"] = all(r["valid"] for r in (row["reference"], row["candidate"])) and row[
                "reference"
            ].get("digest") == row["candidate"].get("digest")
            print(family + "::" + name, row["match"], flush=True)
            (args.output / "summary.json").write_text(json.dumps(rows, indent=2) + "\n")
    inventory = json.loads(Path(__file__).with_name("inventory.json").read_text())["interfaces"]
    unmeasured = sorted(r["id"] for r in inventory if r["scope"] == "cpu" and r["id"] not in rows)
    (args.output / "coverage.json").write_text(
        json.dumps(dict(unmeasured=unmeasured), indent=2) + "\n"
    )
    print(
        "semantic matches",
        sum(r["match"] for r in rows.values()),
        "/",
        len(rows),
        "unmeasured",
        len(unmeasured),
    )
    raise SystemExit(1 if unmeasured or any(not r["match"] for r in rows.values()) else 0)


if __name__ == "__main__":
    main()
