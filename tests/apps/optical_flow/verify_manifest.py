#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""CPU-only fixture hash and stream-shape check."""

from __future__ import annotations

import hashlib
import json
import subprocess
import sys
from pathlib import Path


def main() -> int:
    manifest_path = Path(sys.argv[1])
    item = json.loads(manifest_path.read_text())["fixture"]
    media = manifest_path.parent / item["path"]
    assert hashlib.sha256(media.read_bytes()).hexdigest() == item["sha256"]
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
    assert info["codec_name"] == item["codec"], info
    assert (info["width"], info["height"]) == (item["width"], item["height"]), info
    assert int(info["nb_frames"]) == item["frames"], info
    assert info["r_frame_rate"] == item["frame_rate"], info
    print("Optical flow fixture manifest passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
