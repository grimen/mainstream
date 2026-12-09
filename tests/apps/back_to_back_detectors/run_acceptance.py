#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run the unmodified back-to-back detectors app with open detector fixtures."""

import argparse
import hashlib
import json
import os
import re
import subprocess
import tempfile
from pathlib import Path


def set_key(text, key, value):
    pattern = re.compile(rf"^{re.escape(key)}=.*$", re.MULTILINE)
    if pattern.search(text):
        return pattern.sub(f"{key}={value}", text)
    return text.replace("[property]", f"[property]\n{key}={value}", 1)


def validate_native_output(text):
    if "End of stream" not in text:
        raise AssertionError("app did not reach EOS")
    frames = re.findall(
        r"Frame Number = (\d+) Vehicle Count = (\d+) Person Count = (\d+) Face Count = (\d+)",
        text,
    )
    if len(frames) < 3:
        raise AssertionError("fewer than three detector output frames")
    if not any(int(vehicle) > 0 and int(face) > 0 for _, vehicle, _, face in frames):
        raise AssertionError("primary and secondary detector counts are absent")
    if not re.search(r"Face found for parent object .* \(type=Vehicle\)", text):
        raise AssertionError("secondary face is not attached to the primary vehicle")


def write_configs(work, source, model, parser):
    labels_primary = work / "labels-primary.txt"
    labels_primary.write_text("Vehicle\nTwoWheeler\nPerson\nRoadsign\n")
    labels_secondary = work / "labels-secondary.txt"
    labels_secondary.write_text("Face\n")
    primary = (source / "primary_detector_config.txt").read_text()
    secondary = (source / "config_infer_primary_yoloV8_face.txt").read_text()
    updated = []
    for text, labels, engine in (
        (primary, labels_primary, work / "primary.engine"),
        (secondary, labels_secondary, work / "secondary.engine"),
    ):
        for key in ("onnx-file", "labelfile-path", "custom-lib-path", "parse-bbox-func-name"):
            value = {
                "onnx-file": model,
                "labelfile-path": labels,
                "custom-lib-path": parser,
                "parse-bbox-func-name": "NvDsInferParseCustomYoloV4",
            }[key]
            text = set_key(text, key, value)
        text = set_key(text, "model-engine-file", engine)
        text = set_key(text, "network-mode", "2")
        text = set_key(text, "infer-dims", "3;416;416")
        text = set_key(text, "output-instance-mask", "0")
        text = set_key(text, "cluster-mode", "4")
        text = set_key(text, "network-type", "0")
        updated.append(text)
    (work / "primary_detector_config.txt").write_text(updated[0])
    (work / "config_infer_primary_yoloV8_face.txt").write_text(updated[1])


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--app", type=Path, required=True)
    parser.add_argument("--parser", type=Path, required=True)
    parser.add_argument("--plugin-dir", type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    source = root / "examples/nvidia/deepstream_reference_apps/legacy_apps/back-to-back-detectors"
    manifest = json.loads((root / "tests/fixtures/back_to_back_detectors/manifest.json").read_text())
    for relative, expected in manifest["source_sha256"].items():
        if hashlib.sha256((source / relative).read_bytes()).hexdigest() != expected:
            raise RuntimeError(f"upstream source changed: {relative}")
    model = root / manifest["model_path"]
    clip = root / manifest["clip_path"]
    for path, expected in ((model, manifest["model_sha256"]), (clip, manifest["clip_sha256"])):
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            raise RuntimeError(f"fixture hash mismatch: {path}")

    with tempfile.TemporaryDirectory(prefix="back_to_back_detectors-back-to-back-") as tmp:
        work = Path(tmp)
        write_configs(work, source, model, args.parser.resolve())
        elementary = work / "input.h264"
        subprocess.run(
            [
                "ffmpeg",
                "-v",
                "error",
                "-y",
                "-i",
                str(clip),
                "-c:v",
                "copy",
                "-bsf:v",
                "h264_mp4toannexb",
                str(elementary),
            ],
            check=True,
        )
        env = dict(
            os.environ,
            GST_PLUGIN_PATH=str(args.plugin_dir),
            HIP_VISIBLE_DEVICES="0",
            LD_LIBRARY_PATH="/opt/rocm/lib",
        )
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        result = subprocess.run(
            [str(args.app), str(elementary)],
            cwd=work,
            env=env,
            text=True,
            capture_output=True,
            timeout=180,
            check=False,
        )
        output = result.stdout + result.stderr
        print(output)
        if result.returncode:
            raise RuntimeError(f"back-to-back-detectors exited {result.returncode}")
        validate_native_output(output)
        print("PASS: primary vehicle, secondary face-parent, at least 3 frames, EOS")


if __name__ == "__main__":
    main()
