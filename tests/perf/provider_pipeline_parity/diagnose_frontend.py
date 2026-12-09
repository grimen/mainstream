#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Explicit ablations: full graph, skipped inference, and skipped message conversion."""

import argparse
import json
import os
import subprocess
import sys
from pathlib import Path

from run_comparison import LEGACY, identity

sys.path.insert(0, str(LEGACY))
from run_e2e import run_one  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ("root", "seed", "repo", "app", "parser-library"):
        parser.add_argument("--" + key, type=Path, required=True)
    parser.add_argument("--seconds", type=int, default=20)
    args = parser.parse_args()
    args.root.mkdir(parents=True, exist_ok=False)
    base = args.root.resolve()
    args.runtime, args.model = "amd", "yolov8s.onnx"
    args.discard_seconds, args.cells = 5, ["n8_b8_tracker0"]
    os.environ.update(
        HIP_VISIBLE_DEVICES="0",
        MAINSTREAM_VA_RENDER_DEVICE="128",
        MAINSTREAM_545_HARDWARE="1",
        MAINSTREAM_MIGRAPHX_GRAPH="1",
        MAINSTREAM_NVINFER_OVERLAP="1",
        MAINSTREAM_NVINFER_TIMING="1",
        MAINSTREAM_NVINFER_YOLO_GPU="1",
        GST_PLUGIN_PATH=str(args.app.resolve().parents[2] / "gst-plugins"),
    )
    observations = []
    for variant in ("full", "skip-inference", "skip-inference-no-messages", "full-no-messages"):
        args.root = base / variant
        subprocess.run(
            [
                sys.executable,
                str(Path(__file__).with_name("prepare_root.py")),
                "--seed",
                str(args.seed),
                "--root",
                str(args.root),
                "--parser-library",
                str(args.parser_library),
            ],
            check=True,
        )
        args.binary = args.root / "bin/e2e_bench"
        args.provider_binary = args.root / "bin/provider_bench"
        pgie = args.root / "amd/n8_b8_tracker0/pgie.txt"
        if variant.startswith("skip-inference"):
            pgie.write_text(pgie.read_text().replace("interval=0", "interval=1000000"))
        os.environ["GST_REGISTRY"] = str(args.root / "gst-registry.bin")
        os.environ["MAINSTREAM_MXR_CACHE"] = str(args.root / "amd/mxr-cache")
        if variant.endswith("no-messages"):
            os.environ["PARITY_E2E_NO_MSGCONV"] = "1"
        else:
            os.environ.pop("PARITY_E2E_NO_MSGCONV", None)
        frozen = identity(args)
        result = run_one(args, args.cells[0], 0, args.seconds, "diagnostic")
        observations.append(
            {
                "variant": variant,
                "diagnostic_only": True,
                "identity": frozen,
                "pgie_text": pgie.read_text(),
                "evidence": result,
                "controls": {
                    k: v
                    for k, v in os.environ.items()
                    if k.startswith(("MAINSTREAM_", "PARITY_", "GST_", "HIP_", "HSA_"))
                },
            }
        )
        (base / "diagnostics.json").write_text(json.dumps(observations, indent=2) + "\n")
        print(variant, result["result"].get("pipeline_fps"), result["failures"], flush=True)


if __name__ == "__main__":
    main()
