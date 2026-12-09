#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Isolated finite EOS, short-file looping and overlap-control diagnostics."""

# ruff: noqa: E402
import argparse
import json
import os
import shutil
import subprocess
import sys
from datetime import UTC, datetime
from pathlib import Path

from final_protocol import CONTROLS, freeze, resource_one
from run_comparison import CELLS, LEGACY, effective_batch, gpu_evidence

sys.path.insert(0, str(LEGACY))
from environment import sha256
from observed import execute
from run_e2e import run_one
from stage_receipts import validate_receipts


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--kind", required=True, choices=("finite", "loop", "overlap", "resource"))
    for key in ("root", "seed", "repo", "app", "resource-observer", "receipt-binary"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--seconds", type=int, default=20)
    parser.add_argument("--runs", type=int, default=3)
    args = parser.parse_args()
    for key in ("root", "seed", "repo", "app", "resource_observer", "receipt_binary"):
        setattr(args, key, getattr(args, key).resolve())
    if not 1 <= args.seconds <= 900 or not 1 <= args.runs <= 3:
        parser.error("invalid duration or runs")
    if any(os.environ.get(k) for k in ("LD_PRELOAD", "PARITY_E2E_NO_MSGCONV", "PARITY_E2E_TRACE")):
        parser.error("use an uninstrumented full graph")
    args.runtime, args.model = "amd", "yolov8s.onnx"
    args.cells, args.discard_seconds = list(CELLS), 10
    subprocess.run(
        [
            sys.executable,
            str(Path(__file__).with_name("prepare_root.py")),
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
    os.environ.update(
        CONTROLS,
        GST_PLUGIN_PATH=str(args.app.parents[2] / "gst-plugins"),
        GST_REGISTRY=str(args.root / "gst-registry.bin"),
        MAINSTREAM_MXR_CACHE=str(args.root / "amd/mxr-cache"),
    )
    manifest = dict(
        kind=args.kind,
        diagnostic_only=True,
        started_utc=datetime.now(UTC).isoformat(),
        command=sys.argv,
        controller_sha256=sha256(Path(__file__)),
        rows=[],
    )
    clip = args.root / "assets/sample_1080p_h264_x8.mp4"
    frames = None
    if args.kind in ("finite", "loop"):
        short = args.root / "short.mp4"
        command = [
            "ffmpeg",
            "-v",
            "error",
            "-nostdin",
            "-i",
            str(clip),
            "-t",
            "2",
            "-map",
            "0:v:0",
            "-an",
            "-c",
            "copy",
            str(short),
        ]
        manifest["clip_transform"] = dict(command=command, input_sha256=sha256(clip))
        subprocess.run(command, check=True)
        shutil.move(short, clip)
        probe = subprocess.check_output(
            [
                "ffprobe",
                "-v",
                "error",
                "-count_frames",
                "-select_streams",
                "v:0",
                "-show_entries",
                "stream=nb_read_frames,avg_frame_rate",
                "-of",
                "json",
                str(clip),
            ],
            text=True,
        )
        manifest["clip_transform"].update(output_sha256=sha256(clip), ffprobe=json.loads(probe))
        frames = int(json.loads(probe)["streams"][0]["nb_read_frames"])
    frozen = freeze(args)
    manifest["identity"] = frozen
    output = args.root / "followup.json"

    def save():
        output.write_text(json.dumps(manifest, indent=2) + "\n")

    save()
    if args.kind == "finite":
        tasks = [(cell, "1", 1) for cell in CELLS]
    elif args.kind in ("loop", "resource"):
        tasks = [(cell, "1", 1) for cell in ("n8_b8_tracker0", "n16_b16_tracker0")]
    else:
        tasks = [
            ("n8_b8_tracker0", mode, run)
            for run in range(1, args.runs + 1)
            for mode in (("1", "0") if run % 2 else ("0", "1"))
        ]
    for cell, mode, run in tasks:
        if freeze(args) != frozen:
            raise SystemExit("frozen input or runtime changed")
        os.environ["MAINSTREAM_NVINFER_OVERLAP"] = mode
        controls = dict(CONTROLS, MAINSTREAM_NVINFER_OVERLAP=mode)
        tag = f"{args.kind}-{mode}-{run}"
        if args.kind == "finite":
            directory = args.root / "amd" / cell
            log = directory / (tag + ".log")
            pgie = directory / "pgie.txt"
            command = [
                str(args.receipt_binary),
                "amd",
                str(clip),
                str(pgie),
                cell.split("_")[0][1:],
                cell.split("_")[1][1:],
                str(effective_batch(cell)),
                cell[-1],
                str(args.root / "assets/msgconv.ini"),
            ]
            evidence = execute(
                command,
                "amd",
                log,
                90,
                [
                    args.receipt_binary,
                    clip,
                    pgie,
                    args.root / "assets/libnvdsinfer_custom_impl_Yolo.so",
                ],
            )
            checked = validate_receipts(
                log.read_text(), int(cell.split("_")[0][1:]), frames, effective_batch(cell), "amd"
            )
            failures = list(checked["failures"]) + gpu_evidence(log.read_text())["failures"]
            if evidence["returncode"] or evidence["timeout"] or not evidence["artifacts_unchanged"]:
                failures.append("execution_failed")
            path = log.with_suffix(".audit.json")
            evidence = dict(
                execution=evidence, receipts=checked, controls=controls, failures=failures
            )
        else:
            evidence = (
                resource_one(args, cell, args.seconds, tag)
                if args.kind == "resource"
                else run_one(args, cell, 0, args.seconds, tag)
            )
            path = args.root / "amd" / cell / (tag + ".json")
            decode = gpu_evidence(path.with_suffix(".log").read_text())
            evidence["gpu_decode"] = decode
            failures = list(evidence["failures"]) + decode["failures"]
            evidence["controls"] = controls
        path.write_text(json.dumps(evidence, indent=2) + "\n")
        row = dict(
            cell=cell,
            overlap=mode,
            run=run,
            evidence=str(path.relative_to(args.root)),
            evidence_sha256=sha256(path),
            failures=failures,
            valid=not failures,
        )
        if args.kind != "finite":
            row["rate"] = evidence["result"].get("pipeline_fps")
        manifest["rows"].append(row)
        save()
        print(args.kind, cell, mode, run, row.get("rate"), failures, flush=True)
        if failures or freeze(args) != frozen:
            raise SystemExit("invalid observation; evidence preserved")
    manifest.update(complete=True, finished_utc=datetime.now(UTC).isoformat())
    save()


if __name__ == "__main__":
    main()
