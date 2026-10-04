#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Generate fixed geometric ROI targets without consulting app output."""
import hashlib
import json
import subprocess
from pathlib import Path

HERE = Path(__file__).resolve().parent
APP = HERE.parents[2] / "src/apps/sample_apps/deepstream-preprocess-test"
ROIS = [
    [[300, 200, 700, 800], [1300, 300, 600, 700]],
    [[860, 300, 900, 500], [50, 300, 500, 700]],
    [[50, 300, 500, 700], [650, 300, 500, 500], [1300, 300, 600, 700]],
    [[0, 0, 1920, 1080]],  # source 3 has process-on-roi=0: full frame
]


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    clips = []
    for source, rois in enumerate(ROIS):
        output = HERE / f"roi_source_{source}.mp4"
        filters = []
        for x, y, width, height in rois:
            cx, cy = x + width // 2, y + height // 2
            filters.append(f"drawbox=x={cx - 24}:y={cy - 24}:w=48:h=48:color=white:t=fill")
        # Source 0-2 also have one red target outside all configured ROIs.
        if source < 3:
            filters.append("drawbox=x=1850:y=30:w=48:h=48:color=red:t=fill")
        subprocess.run(["ffmpeg", "-nostdin", "-hide_banner", "-loglevel", "error", "-y",
                        "-f", "lavfi", "-i", "color=c=black:s=1920x1080:r=1",
                        "-vf", ",".join(filters), "-frames:v", "3", "-an", "-c:v", "libx264",
                        "-preset", "medium", "-crf", "12", "-pix_fmt", "yuv420p",
                        "-movflags", "+faststart", str(output)], check=True)
        clips.append(output)
    manifest = {
        "provenance": "analytic ROI geometry from shipped config; synthetic geometric targets",
        "seed": 453, "input_size": [1920, 1080], "frames_per_clip": 3,
        "preprocess_sha256": digest(APP / "config_preprocess.txt"),
        "infer_sha256": digest(APP / "config_infer.txt"),
        "input_sha256": {clip.name: digest(clip) for clip in clips},
        "tensor_shape": [8, 3, 544, 960], "tensor_name": "input_1:0",
        "preprocess_unique_id": 5, "target_gie_id": 1,
        "source_roi_counts": [2, 2, 3, 1], "rois": ROIS,
        "minimum_inside_detections": 1, "max_outside_detections": 0,
        "required_infer_mode": "input-tensor-meta", "model_sha256": None,
        "box_tolerance_px": 2,
    }
    (HERE / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print("generated", len(clips), "clips")


if __name__ == "__main__":
    main()
