#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Copy frozen inputs into a new experiment; never update an existing root."""

# ruff: noqa: E402
import argparse
import json
import shutil
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "ds_parity"))
from environment import sha256
from generate_configs import generate


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--seed", type=Path, required=True)
    parser.add_argument("--root", type=Path, required=True)
    parser.add_argument("--parser-library", type=Path, required=True)
    args = parser.parse_args()
    args.seed, args.root = args.seed.resolve(), args.root.resolve()
    args.root.mkdir(parents=True, exist_ok=False)
    (args.root / "assets").mkdir()
    for name in ("yolov8s.onnx", "sample_1080p_h264_x8.mp4", "labels_coco.txt", "msgconv.ini"):
        shutil.copyfile(args.seed / "assets" / name, args.root / "assets" / name)
    if (
        sha256(args.root / "assets/yolov8s.onnx")
        != "b35a053ce4c2eefe2d6ca47f982a5f5f4a50a47c077c3ee12b2a1fffffe9a5b7"
    ):
        raise SystemExit("frozen YOLOv8s model mismatch")
    shutil.copyfile(args.parser_library, args.root / "assets/libnvdsinfer_custom_impl_Yolo.so")
    shutil.copytree(args.seed / "bin", args.root / "bin")
    generate("amd", args.root, args.root, "yolov8s.onnx")
    shutil.copytree(args.seed / "amd/mxr-cache", args.root / "amd/mxr-cache")
    (args.root / "setup.json").write_text(
        json.dumps(
            {
                "seed": str(args.seed),
                "parser": str(args.parser_library.resolve()),
                "assets": {p.name: sha256(p) for p in (args.root / "assets").iterdir()},
                "binaries": {
                    p.name: sha256(p) for p in (args.root / "bin").iterdir() if p.is_file()
                },
            },
            indent=2,
        )
        + "\n"
    )


if __name__ == "__main__":
    main()
