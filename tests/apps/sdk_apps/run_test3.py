#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests/apps/yolo_deepstream"))
from run_acceptance import write_configs  # noqa: E402


def main():
    parser = argparse.ArgumentParser()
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

    with tempfile.TemporaryDirectory(prefix="sdk_apps-test3-") as tmp:
        work = Path(tmp)
        write_configs(
            work, source, {"model": model.resolve(), "clip": clip.resolve()}, args.parser.resolve()
        )
        shutil.copy2(work / "config_infer_primary_yoloV4.txt", work / "dstest3_pgie_config.txt")
        shutil.copy2(source / "labels.txt", work / "labels.txt")
        uri = clip.resolve().as_uri()
        plugin_path = str(args.plugin_dir.resolve())
        logger_standin = args.plugin_dir.resolve().parent / "gst-plugins-test3-standin"
        if logger_standin.is_dir():
            plugin_path += os.pathsep + str(logger_standin)
        env = dict(os.environ)
        env.update(
            HIP_VISIBLE_DEVICES="0",
            MAINSTREAM_VA_RENDER_DEVICE="128",
            GST_PLUGIN_PATH=plugin_path,
            GST_REGISTRY=str(work / "registry.bin"),
            LD_LIBRARY_PATH="/opt/rocm/lib"
            + (os.pathsep + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else ""),
        )
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        result = subprocess.run(
            [str(args.app.resolve()), uri, uri],
            cwd=work,
            env=env,
            text=True,
            capture_output=True,
            timeout=300,
        )
        output = result.stdout + result.stderr
        print(output)
        if result.returncode:
            raise RuntimeError(f"deepstream-test3 exited {result.returncode}")
        if f"Now playing: {uri}, {uri}," not in output:
            raise RuntimeError("test3 did not launch both real input URIs")
        if (
            "Overriding infer-config batch-size" not in output
            or "with number of sources (2)" not in output
        ):
            raise RuntimeError("test3 did not infer a two-source batch")
        observed = {0: [], 1: []}
        for frame, source, objects in re.findall(
            r"SDK_APPS_TEST3 frame=(\d+) source=(\d+) objects=(\d+)", output
        ):
            source_id = int(source)
            if source_id not in observed:
                raise RuntimeError(f"unexpected source ID {source_id}")
            observed[source_id].append((int(frame), int(objects)))
        for source_id, frames in observed.items():
            detected = [(frame, objects) for frame, objects in frames if objects > 0]
            if len(frames) < 3 or len(detected) < 2 or len({frame for frame, _ in detected}) < 2:
                raise RuntimeError(f"source {source_id} lacks real YOLO output: {frames}")
        if "End of stream" not in output or "Deleting pipeline" not in output:
            raise RuntimeError("test3 did not complete both streams")
        total = sum(len(frames) for frames in observed.values())
        detected = sum(sum(objects > 0 for _, objects in frames) for frames in observed.values())
        print(f"PASS: deepstream-test3 real YOLO frames={total} detection_frames={detected} two_sources=2")


if __name__ == "__main__":
    main()
