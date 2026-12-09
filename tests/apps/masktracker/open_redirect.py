#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Stage pinned assets for the unchanged MaskTracker app and configuration."""

from __future__ import annotations

import hashlib
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

import numpy as np

CLOSED_PREFIX = "/opt/nvidia/deepstream/deepstream"
CLOSED_TRACKER = CLOSED_PREFIX + "/lib/libnvds_nvmultiobjecttracker.so"
CLOSED_YML = CLOSED_PREFIX + "/samples/configs/deepstream-app/config_tracker_MaskTracker.yml"


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def config_clip(config: Path) -> Path:
    uri = None
    for line in config.read_text().splitlines():
        text = line.split("#", 1)[0].strip()
        if text.startswith("uri=file://"):
            uri = text[len("uri=file://") :]
            break
    if not uri:
        raise SystemExit("config has no file uri")
    return (config.parent / uri).resolve()


def write_calibration(path: Path, clip: Path) -> None:
    result = subprocess.run(
        [
            "ffmpeg",
            "-v",
            "error",
            "-i",
            str(clip),
            "-frames:v",
            "1",
            "-vf",
            "scale=960:544",
            "-f",
            "rawvideo",
            "-pix_fmt",
            "rgb24",
            "-",
        ],
        check=True,
        capture_output=True,
    )
    pixels = np.frombuffer(result.stdout, dtype=np.uint8).reshape(544, 960, 3)
    tensor = pixels.transpose(2, 0, 1).astype(np.float32) / 255.0
    values = " ".join(format(value, ".8g") for value in tensor.ravel())
    path.write_text(
        "mainstream-int8-calib 1\nname input_1:0\nshape 1 3 544 960\nsamples 1\n" + values + "\n"
    )


def stage_application(config: Path, tracker: Path, yml: Path, clip: Path) -> Path:
    root = Path(tempfile.mkdtemp(prefix="masktracker-sample-"))
    configs = root / "configs"
    configs.mkdir()
    for source in config.parent.glob("*.txt"):
        shutil.copyfile(source, configs / source.name)
    (configs / "track_results").mkdir()

    people = root / "models" / "PeopleNet"
    people.mkdir(parents=True)
    source_model = Path(os.environ["MASKTRACKER_PEOPLENET_ONNX"]).resolve()
    people.joinpath(source_model.name).symlink_to(source_model)
    people.joinpath("labels.txt").symlink_to(source_model.parent / "labels.txt")
    write_calibration(people / "resnet34_peoplenet_int8.txt", clip)

    streams = root / "streams"
    streams.mkdir()
    streams.joinpath("bodypose.mp4").symlink_to(clip)
    lib = root / "lib" / Path(CLOSED_TRACKER).name
    yml_dest = root / CLOSED_YML[len(CLOSED_PREFIX) + 1 :]
    lib.parent.mkdir(parents=True)
    yml_dest.parent.mkdir(parents=True)
    lib.symlink_to(tracker)
    yml_dest.symlink_to(yml)
    return root


def main() -> int:
    if len(sys.argv) != 9 or sys.argv[3] != "-c":
        raise SystemExit("usage: open_redirect.py observer app -c config trace tracker yml clip")
    observer, app, config, _trace, tracker, yml, clip = (
        Path(sys.argv[1]),
        Path(sys.argv[2]),
        Path(sys.argv[4]),
        Path(sys.argv[5]),
        Path(sys.argv[6]).resolve(),
        Path(sys.argv[7]).resolve(),
        Path(sys.argv[8]).resolve(),
    )
    for path in (observer, app, config, tracker, yml, clip):
        if not path.is_file():
            raise SystemExit(f"redirect input missing: {path}")
    opened = config_clip(config)
    if opened.is_file() and sha256(opened) != sha256(clip):
        raise SystemExit(f"config uri {opened} is not the pinned clip {clip}")
    if str(tracker) == CLOSED_TRACKER:
        raise SystemExit("refusing the closed tracker path")

    root = stage_application(config, tracker, yml, clip)
    os.environ["MAINSTREAM_SAMPLE_ROOT"] = str(root)
    os.environ.pop("DISPLAY", None)
    os.environ.pop("WAYLAND_DISPLAY", None)
    os.environ.pop("HIP_VISIBLE_DEVICES", None)
    sys.argv = [str(observer), *sys.argv[2:]]
    sys.argv[3] = str(root / "configs" / config.name)
    from trace_observer import main as observe

    return observe()


if __name__ == "__main__":
    sys.exit(main())
