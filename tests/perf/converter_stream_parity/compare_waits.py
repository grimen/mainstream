#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Alternate converter wait modes in the same frozen full-pipeline binary."""

# ruff: noqa: E402
import argparse
import json
import os
import statistics
import subprocess
import sys
from datetime import UTC, datetime
from pathlib import Path

SHARED = Path(__file__).resolve().parents[1] / "provider_pipeline_parity"
sys.path.insert(0, str(SHARED))
sys.path.insert(0, str(SHARED.parent / "ds_parity"))
from environment import sha256
from run_comparison import CELLS, gpu_evidence, identity
from run_e2e import run_one, validate_pgie


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("root", "seed", "repo", "app"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--seconds", type=int, default=20)
    parser.add_argument("--runs", type=int, default=3)
    parser.add_argument("--cells", default="n8_b8_tracker0")
    parser.add_argument("--variants", default="device,stream,ready,private")
    args = parser.parse_args()
    args.root, args.seed = args.root.resolve(), args.seed.resolve()
    args.repo, args.app = args.repo.resolve(), args.app.resolve()
    args.runtime, args.model = "amd", "yolov8s.onnx"
    args.discard_seconds, args.cells = 5, args.cells.split(",")
    args.variants = args.variants.split(",")
    if not 1 <= args.seconds <= 3600 or not 1 <= args.runs <= 3:
        parser.error("invalid duration or runs")
    if (
        not args.cells
        or not set(args.cells) <= set(CELLS)
        or len(set(args.cells)) != len(args.cells)
        or not args.variants
        or not set(args.variants) <= {"device", "stream", "ready", "private"}
        or len(set(args.variants)) != len(args.variants)
    ):
        parser.error("invalid cells or variants")
    subprocess.run(
        [
            sys.executable,
            str(SHARED / "prepare_root.py"),
            "--root",
            str(args.root),
            "--seed",
            str(args.seed),
            "--parser-library",
            str(args.seed / "assets/libnvdsinfer_custom_impl_Yolo.so"),
        ],
        check=True,
    )
    args.binary, args.provider_binary = (
        args.root / "bin/e2e_bench",
        args.root / "bin/provider_bench",
    )
    for cell in args.cells:
        if validate_pgie(
            args.root / "amd" / cell / "pgie.txt",
            args.root,
            args.model,
            int(cell.split("_")[1][1:]),
        ):
            parser.error("configuration mismatch")
    if any(os.environ.get(k) for k in ("PARITY_E2E_NO_MSGCONV", "PARITY_E2E_TRACE", "LD_PRELOAD")):
        parser.error("use an isolated observation for profilers or ablations")
    os.environ.update(
        GST_PLUGIN_PATH=str(args.app.parents[2] / "gst-plugins"),
        GST_REGISTRY=str(args.root / "gst-registry.bin"),
        HIP_VISIBLE_DEVICES="0",
        MAINSTREAM_VA_RENDER_DEVICE="128",
        MAINSTREAM_545_HARDWARE="1",
        MAINSTREAM_MXR_CACHE=str(args.root / "amd/mxr-cache"),
        MAINSTREAM_MIGRAPHX_GRAPH="1",
        MAINSTREAM_NVINFER_OVERLAP="1",
        MAINSTREAM_NVINFER_TIMING="1",
        MAINSTREAM_NVINFER_YOLO_GPU="1",
    )
    for factory in ("nvstreammux", "nvinfer", "nvmsgconv", "nvurisrcbin", "nvvideoconvert"):
        subprocess.run(["gst-inspect-1.0", factory], stdout=subprocess.DEVNULL, check=True)
    frozen = identity(args)
    manifest = dict(
        protocol="converter-stream-comparison-v3",
        identity=frozen,
        controller_sha256=sha256(Path(__file__)),
        command=sys.argv,
        started_utc=datetime.now(UTC).isoformat(),
        seconds=args.seconds,
        discard_seconds=args.discard_seconds,
        variant_controls={
            "device": {"stream_wait": "0", "va_ready": "0", "private_stream": "0"},
            "stream": {"stream_wait": "1", "va_ready": "0", "private_stream": "0"},
            "ready": {"stream_wait": "1", "va_ready": "1", "private_stream": "0"},
            "private": {"stream_wait": "1", "va_ready": "1", "private_stream": "1"},
        },
        rows=[],
    )
    output = args.root / "wait-comparison.json"

    def save():
        manifest["summary"] = []
        for cell in args.cells:
            summary = {"cell": cell, "diagnostic_only": args.seconds < 300 or args.runs != 3}
            medians = {}
            for mode in args.variants:
                rows = [r for r in manifest["rows"] if r["cell"] == cell and r["mode"] == mode]
                if len(rows) == args.runs and all(r["valid"] for r in rows):
                    rates = [r["rate"] for r in rows]
                    medians[mode] = statistics.median(rates)
                    summary[mode + "_fps"] = medians[mode]
                    summary[mode + "_range"] = [min(rates), max(rates)]
            if len(medians) == len(args.variants) and len(medians) > 1:
                summary["speedup"] = medians[args.variants[-1]] / medians[args.variants[0]]
            manifest["summary"].append(summary)
        output.write_text(json.dumps(manifest, indent=2) + "\n")

    save()
    for index in range(1, args.runs + 1):
        for cell in args.cells:
            for mode in args.variants if index % 2 else reversed(args.variants):
                os.environ["MAINSTREAM_CONVERT_STREAM_WAIT"] = "0" if mode == "device" else "1"
                os.environ["MAINSTREAM_CONVERT_VA_READY"] = (
                    "1" if mode in ("ready", "private") else "0"
                )
                os.environ["MAINSTREAM_CONVERT_PRIVATE_STREAM"] = "1" if mode == "private" else "0"
                if identity(args) != frozen:
                    raise SystemExit("source, binary, input or configuration changed")
                tag = f"{mode}-{index}"
                result = run_one(args, cell, 0, args.seconds, tag)
                path = args.root / "amd" / cell / (tag + ".json")
                decode = gpu_evidence(path.with_suffix(".log").read_text())
                result["gpu_decode"] = decode
                result["wait_mode"] = os.environ["MAINSTREAM_CONVERT_STREAM_WAIT"]
                result["va_ready_mode"] = os.environ["MAINSTREAM_CONVERT_VA_READY"]
                result["private_stream_mode"] = os.environ["MAINSTREAM_CONVERT_PRIVATE_STREAM"]
                path.write_text(json.dumps(result, indent=2) + "\n")
                failures = result["failures"] + decode["failures"]
                manifest["rows"].append(
                    dict(
                        cell=cell,
                        mode=mode,
                        run=index,
                        rate=result["result"].get("pipeline_fps"),
                        failures=failures,
                        valid=not failures,
                        evidence=str(path.relative_to(args.root)),
                        evidence_sha256=sha256(path),
                    )
                )
                save()
                print(cell, mode, index, result["result"].get("pipeline_fps"), failures, flush=True)
                if failures or identity(args) != frozen:
                    raise SystemExit("invalid observation; evidence preserved")
    manifest["finished_utc"] = datetime.now(UTC).isoformat()
    save()


if __name__ == "__main__":
    main()
