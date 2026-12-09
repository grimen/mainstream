#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Validate MaskTracker through its native KITTI tracks and rendered MP4."""

from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

import numpy as np


def read_tracks(directory: Path) -> list[dict]:
    frames = []
    for path in sorted(directory.glob("*.txt")):
        objects = []
        for line in path.read_text().splitlines():
            fields = line.split()
            if len(fields) < 8:
                continue
            left, top, right, bottom = map(float, fields[5:9])
            objects.append(
                {
                    "id": int(fields[1]),
                    "bbox": [left, top, right - left, bottom - top],
                }
            )
        frames.append({"frame": int(path.stem.rsplit("_", 1)[1]), "objects": objects})
    return frames


def video_size(path: Path) -> tuple[int, int]:
    result = subprocess.run(
        [
            "ffprobe",
            "-v",
            "error",
            "-select_streams",
            "v:0",
            "-show_entries",
            "stream=width,height",
            "-of",
            "csv=p=0:s=x",
            str(path),
        ],
        check=True,
        text=True,
        capture_output=True,
    )
    width, height = result.stdout.strip().split("x")
    return int(width), int(height)


def decode(path: Path, width: int, height: int, scale: bool) -> np.ndarray:
    command = ["ffmpeg", "-v", "error", "-i", str(path)]
    if scale:
        command += ["-vf", f"scale={width}:{height}"]
    command += ["-f", "rawvideo", "-pix_fmt", "rgb24", "-"]
    result = subprocess.run(command, check=True, capture_output=True)
    frame_size = width * height * 3
    if not result.stdout or len(result.stdout) % frame_size:
        raise RuntimeError("decoded video has missing or partial frames")
    return np.frombuffer(result.stdout, dtype=np.uint8).reshape(-1, height, width, 3)


def add_rendered_masks(frames: list[dict], source: np.ndarray, rendered: np.ndarray) -> None:
    height, width = source.shape[1:3]
    source_width, source_height = 1280, 720
    sx, sy = width / source_width, height / source_height
    for entry in frames:
        index = entry["frame"]
        if index >= len(source) or index >= len(rendered):
            raise RuntimeError(f"track frame {index} is absent from rendered output")
        for obj in entry["objects"]:
            x, y, w, h = obj["bbox"]
            x, y, w, h = x * sx, y * sy, w * sx, h * sy
            obj["bbox"] = [x, y, w, h]
            mask_width, mask_height = max(1, round(w)), max(1, round(h))
            left = max(0, round(x) + 3)
            top = max(0, round(y) + 3)
            right = min(width, round(x + w) - 3)
            bottom = min(height, round(y + h) - 3)
            if left >= right or top >= bottom:
                changed = np.zeros((0, 0), dtype=bool)
                ys, xs = np.array([], dtype=int), np.array([], dtype=int)
            else:
                before = source[index, top:bottom, left:right].astype(np.int16)
                after = rendered[index, top:bottom, left:right].astype(np.int16)
                changed = np.max(np.abs(after - before), axis=2) > 40
                ys, xs = np.nonzero(changed)
            if len(xs):
                bounds = [
                    int(left + xs.min() - round(x)),
                    int(top + ys.min() - round(y)),
                    int(left + xs.max() - round(x)),
                    int(top + ys.max() - round(y)),
                ]
            else:
                bounds = [0, 0, 0, 0]
            obj["mask"] = {
                "width": mask_width,
                "height": mask_height,
                "positive_pixels": int(changed.sum()),
                "active_bounds": bounds,
            }


def main() -> int:
    if len(sys.argv) != 8 or sys.argv[2] != "-c":
        raise SystemExit("usage: trace_observer.py app -c config trace tracker yml clip")
    app = Path(sys.argv[1])
    config = Path(sys.argv[3])
    trace = Path(sys.argv[4])
    clip = Path(sys.argv[7])
    if not app.is_file() or not config.is_file() or not clip.is_file():
        raise SystemExit("observer missing app, config, or pinned clip")
    if trace.exists():
        raise SystemExit("trace already exists")

    env = os.environ.copy()
    env["HIP_VISIBLE_DEVICES"] = "0"
    result = subprocess.run(
        [str(app), "-c", str(config)],
        cwd=str(config.parent),
        env=env,
        text=True,
        capture_output=True,
        check=False,
    )
    sys.stderr.write(result.stderr)
    sys.stderr.write(result.stdout)
    if result.returncode != 0:
        raise SystemExit(f"deepstream-app exited {result.returncode}")
    if "Received EOS" not in result.stdout and "Received EOS" not in result.stderr:
        raise SystemExit("deepstream-app did not report EOS")

    output = config.parent / "out.mp4"
    if not output.is_file():
        raise SystemExit("app did not produce its configured MP4 output")
    width, height = video_size(output)
    source = decode(clip, width, height, scale=True)
    rendered = decode(output, width, height, scale=False)
    frames = read_tracks(config.parent / "track_results")
    add_rendered_masks(frames, source, rendered)
    capture = {
        "origin": "deepstream-app:deepstream-masktracker",
        "observation": "kitti+rendered-video",
        "frames": frames,
        "eos": True,
    }
    trace.write_text(json.dumps(capture))
    print(f"observer: frames={len(frames)} rendered={len(rendered)} size={width}x{height}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
