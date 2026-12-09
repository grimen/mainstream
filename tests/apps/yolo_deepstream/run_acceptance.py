#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import argparse
import hashlib
import json
import math
import os
import re
import subprocess
import tempfile
from pathlib import Path


def set_key(text, section, key, value):
    section_pattern = re.compile(
        rf"(^\[{re.escape(section)}\]\s*\n)(.*?)(?=^\[|\Z)",
        re.MULTILINE | re.DOTALL,
    )
    match = section_pattern.search(text)
    if not match:
        raise ValueError(f"missing config section [{section}]")
    block = match.group(2)
    key_pattern = re.compile(rf"^{re.escape(key)}=.*$", re.MULTILINE)
    replacement = f"{key}={value}"
    if key_pattern.search(block):
        block = key_pattern.sub(replacement, block, count=1)
    else:
        block = replacement + "\n" + block
    return text[: match.start(2)] + block + text[match.end(2) :]


def validate_result(kitti_dir, app_output, video_metadata):
    if "App run successful" not in app_output:
        raise AssertionError("deepstream-app did not complete successfully")

    detections = []
    detected_frames = set()
    for path in sorted(Path(kitti_dir).glob("00_000_*.txt")):
        for line in path.read_text().splitlines():
            fields = line.split()
            if len(fields) != 16:
                raise AssertionError(f"malformed KITTI detection in {path.name}: {line}")
            try:
                values = [float(value) for value in fields[1:]]
            except ValueError as error:
                raise AssertionError(f"non-numeric KITTI detection: {line}") from error
            if not all(math.isfinite(value) for value in values):
                raise AssertionError(f"non-finite KITTI detection: {line}")
            left, top, right, bottom = values[3:7]
            confidence = values[-1]
            if right <= left or bottom <= top:
                raise AssertionError(f"invalid detection rectangle: {line}")
            if not 0.0 < confidence <= 1.0:
                raise AssertionError(f"invalid detection confidence: {line}")
            detections.append((fields[0], confidence))
            detected_frames.add(path.name)

    if len(detected_frames) < 3:
        raise AssertionError("fewer than three frames contain YOLO detections")
    labels = {label for label, _ in detections}
    if not labels.intersection({"person", "car"}):
        raise AssertionError(f"expected person or car detections, got {sorted(labels)}")
    if video_metadata.get("codec_type") != "video":
        raise AssertionError("rendered MP4 has no video stream")
    if int(video_metadata.get("width", 0)) <= 0 or int(video_metadata.get("height", 0)) <= 0:
        raise AssertionError("rendered MP4 has invalid dimensions")
    if int(video_metadata.get("nb_read_frames", 0)) < 3:
        raise AssertionError("rendered MP4 has fewer than three decodable frames")
    return len(detected_frames), len(detections), int(video_metadata["nb_read_frames"])


def write_configs(work, source, model, parser):
    app = (source / "deepstream_app_config_yolo.txt").read_text()
    for section, key, value in (
        ("application", "gie-kitti-output-dir", work / "kitti"),
        ("source0", "uri", model["clip"].as_uri()),
        ("source0", "num-sources", "1"),
        ("streammux", "batch-size", "1"),
        ("primary-gie", "batch-size", "1"),
        ("primary-gie", "config-file", work / "config_infer_primary_yoloV4.txt"),
        ("primary-gie", "labelfile-path", source / "labels.txt"),
        ("sink0", "output-file", work / "yolov4.mp4"),
    ):
        app = set_key(app, section, key, str(value))
    (work / "deepstream_app_config_yolo.txt").write_text(app)

    infer = (source / "config_infer_primary_yoloV4.txt").read_text()
    for key, value in (
        ("onnx-file", model["model"]),
        ("model-engine-file", work / "yolov4.engine"),
        ("labelfile-path", source / "labels.txt"),
        ("custom-lib-path", parser),
        ("batch-size", "1"),
        ("network-mode", "2"),
        ("parse-bbox-func-name", "NvDsInferParseCustomYoloV4"),
    ):
        infer = set_key(infer, "property", key, str(value))
    (work / "config_infer_primary_yoloV4.txt").write_text(infer)


def probe_video(path):
    result = subprocess.run(
        [
            "ffprobe",
            "-v",
            "error",
            "-select_streams",
            "v:0",
            "-count_frames",
            "-show_entries",
            "stream=codec_type,width,height,nb_read_frames",
            "-of",
            "json",
            str(path),
        ],
        check=True,
        capture_output=True,
        text=True,
    )
    streams = json.loads(result.stdout).get("streams", [])
    if len(streams) != 1:
        raise AssertionError("rendered MP4 must contain exactly one video stream")
    return streams[0]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--app", type=Path, required=True)
    parser.add_argument("--parser", type=Path, required=True)
    parser.add_argument("--plugin-dir", type=Path, required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[3]
    source = root / "examples/nvidia/yolo_deepstream/deepstream_yolo"
    manifest = json.loads((root / "tests/fixtures/yolo_deepstream/manifest.json").read_text())
    model = root / manifest["model_path"]
    clip = root / manifest["clip_path"]
    for path, expected in ((model, manifest["model_sha256"]), (clip, manifest["clip_sha256"])):
        if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
            raise RuntimeError(f"fixture hash mismatch: {path}")

    with tempfile.TemporaryDirectory(prefix="yolo_deepstream-yolo-") as tmp:
        work = Path(tmp)
        (work / "kitti").mkdir()
        write_configs(
            work,
            source,
            {"model": model.resolve(), "clip": clip.resolve()},
            args.parser.resolve(),
        )
        env = dict(os.environ)
        env["GST_PLUGIN_PATH"] = str(args.plugin_dir.resolve())
        if os.environ.get("GST_PLUGIN_PATH"):
            env["GST_PLUGIN_PATH"] += os.pathsep + os.environ["GST_PLUGIN_PATH"]
        env["LD_LIBRARY_PATH"] = "/opt/rocm/lib"
        if os.environ.get("LD_LIBRARY_PATH"):
            env["LD_LIBRARY_PATH"] += os.pathsep + os.environ["LD_LIBRARY_PATH"]
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["MAINSTREAM_VA_RENDER_DEVICE"] = "128"
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        result = subprocess.run(
            [str(args.app.resolve()), "-c", str(work / "deepstream_app_config_yolo.txt")],
            cwd=work,
            env=env,
            text=True,
            capture_output=True,
            timeout=300,
            check=False,
        )
        output = result.stdout + result.stderr
        print(output)
        if result.returncode:
            raise RuntimeError(f"deepstream_yolo exited {result.returncode}")
        metadata = probe_video(work / "yolov4.mp4")
        frames, detections, decoded = validate_result(work / "kitti", output, metadata)
        print(
            f"PASS: deepstream_yolo detection_frames={frames} detections={detections} "
            f"decoded_video_frames={decoded}"
        )


if __name__ == "__main__":
    main()
