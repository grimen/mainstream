#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import argparse
import hashlib
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/apps/yolo_deepstream"))
from run_acceptance import probe_video, validate_result, write_configs  # noqa: E402


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--app-id", choices=("deepstream_app", "deepstream_test5"), required=True)
    parser.add_argument("--app", type=Path, required=True)
    parser.add_argument("--parser", type=Path, required=True)
    parser.add_argument("--plugin-dir", type=Path, required=True)
    args = parser.parse_args()
    source = ROOT / "examples/nvidia/yolo_deepstream/deepstream_yolo"
    manifest = json.loads((ROOT / "tests/fixtures/yolo_deepstream/manifest.json").read_text())
    model = ROOT / manifest["model_path"]
    clip = ROOT / manifest["clip_path"]
    for path, expected in ((model, manifest["model_sha256"]), (clip, manifest["clip_sha256"])):
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            raise RuntimeError(f"fixture hash mismatch: {path}")
    with tempfile.TemporaryDirectory(prefix=f"sdk_apps-{args.app_id}-") as tmp:
        work = Path(tmp)
        (work / "kitti").mkdir()
        write_configs(
            work, source, {"model": model.resolve(), "clip": clip.resolve()}, args.parser.resolve()
        )
        env = dict(os.environ)
        env.update(
            HIP_VISIBLE_DEVICES="0",
            MAINSTREAM_VA_RENDER_DEVICE="128",
            GST_PLUGIN_PATH=str(args.plugin_dir.resolve()),
            GST_REGISTRY=str(work / "registry.bin"),
            LD_LIBRARY_PATH="/opt/rocm/lib"
            + (os.pathsep + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else ""),
        )
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        result = subprocess.run(
            [str(args.app.resolve()), "-c", str(work / "deepstream_app_config_yolo.txt")],
            cwd=work,
            env=env,
            text=True,
            capture_output=True,
            timeout=300,
        )
        output = result.stdout + result.stderr
        print(output)
        if result.returncode:
            raise RuntimeError(f"{args.app_id} application exited {result.returncode}")
        expected_name = "deepstream-app-nvidia" if args.app_id == "deepstream_app" else "deepstream-test5-nvidia"
        marker = "Nvidia DeepStream Demo" if args.app_id == "deepstream_app" else "Nvidia DeepStream Test5"
        binary_text = args.app.read_bytes().decode("latin1", errors="ignore")
        if args.app.name != expected_name or marker not in binary_text:
            raise RuntimeError(f"{args.app_id}: the stock NVIDIA main did not launch")
        metadata = probe_video(work / "yolov4.mp4")
        frames, detections, decoded = validate_result(work / "kitti", output, metadata)
        print(
            f"PASS: {args.app_id} detection_frames={frames} detections={detections} "
            f"decoded_video_frames={decoded}"
        )


if __name__ == "__main__":
    main()
