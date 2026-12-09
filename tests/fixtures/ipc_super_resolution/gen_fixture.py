#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Generate an eight-frame seeded 224x224 H.264 clip on CPU."""

from __future__ import annotations

import random
import subprocess
import tempfile
from pathlib import Path

WIDTH = 224
HEIGHT = 224
FRAMES = 8
SEED = 465


def main() -> None:
    output = Path(__file__).with_name("ipc_sr_224.mp4")
    randomizer = random.Random(SEED)
    with tempfile.TemporaryDirectory(prefix="ipc_super_resolution-raw-") as temporary:
        raw = Path(temporary) / "frames.gray"
        with raw.open("wb") as data:
            for frame in range(FRAMES):
                tiles = [randomizer.randrange(32, 224) for _ in range(28 * 28)]
                for y in range(HEIGHT):
                    for x in range(WIDTH):
                        data.write(bytes([tiles[(y // 8) * 28 + (x // 8)] ^ frame]))
        subprocess.run(
            [
                "ffmpeg",
                "-hide_banner",
                "-loglevel",
                "error",
                "-y",
                "-f",
                "rawvideo",
                "-pixel_format",
                "gray",
                "-video_size",
                "224x224",
                "-framerate",
                "8",
                "-i",
                str(raw),
                "-vf",
                "format=yuv420p",
                "-an",
                "-c:v",
                "libx264",
                "-preset",
                "ultrafast",
                "-crf",
                "12",
                "-bf",
                "0",
                "-g",
                "8",
                "-movflags",
                "+faststart",
                str(output),
            ],
            check=True,
        )
    print(output)


if __name__ == "__main__":
    main()
