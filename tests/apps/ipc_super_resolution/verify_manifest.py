#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""CPU-only source and generated clip provenance check."""

from __future__ import annotations

import hashlib
import json
import subprocess
import sys
from pathlib import Path


def main() -> int:
    repo = Path(sys.argv[1])
    item = json.loads((repo / "tests/fixtures/ipc_super_resolution/manifest.json").read_text())
    app = repo / "examples/nvidia/deepstream_reference_apps/deepstream-ipc-test-sr"
    files = {
        "app_sha256": app / "deepstream_ipc_test_app.c",
        "sr_config_sha256": app / "config_videotemplate.yml",
        "pgie_config_sha256": app / "dsipctest_pgie_config.yml",
        "sgie_config_sha256": app / "dsipctest_sgie_config.yml",
        "sr_custom_source_sha256": app / "video_template_impl/vt_impl.cpp",
    }
    for key, path in files.items():
        assert hashlib.sha256(path.read_bytes()).hexdigest() == item["source"][key], path
    fixture = item["fixture"]
    media = repo / "tests/fixtures/ipc_super_resolution" / fixture["path"]
    assert hashlib.sha256(media.read_bytes()).hexdigest() == fixture["sha256"]
    info = json.loads(
        subprocess.check_output(
            [
                "ffprobe",
                "-v",
                "error",
                "-select_streams",
                "v:0",
                "-show_entries",
                "stream=codec_name,width,height,nb_frames,r_frame_rate",
                "-of",
                "json",
                str(media),
            ],
            text=True,
        )
    )["streams"][0]
    assert info["codec_name"] == fixture["codec"]
    assert [info["width"], info["height"]] == [fixture["width"], fixture["height"]]
    assert int(info["nb_frames"]) == fixture["frames"]
    assert info["r_frame_rate"] == fixture["frame_rate"]
    assert item["oracle"]["sr_width"] == fixture["width"] * item["oracle"]["sr_scale"]
    assert item["oracle"]["sr_height"] == fixture["height"] * item["oracle"]["sr_scale"]
    print("IPC super-resolution source/fixture manifest passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
