#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Generate a seeded horizontal translation clip; video encoding runs on CPU."""

from __future__ import annotations

import random
import subprocess
import tempfile
from pathlib import Path

WIDTH = 1280
HEIGHT = 720
FRAMES = 8
DX = 2
SEED = 454
TILE = 8


def main() -> None:
    output = Path(__file__).with_name("translated_pattern.mp4")
    rng = random.Random(SEED)
    tile_values = [
        [rng.randrange(32, 224) for _ in range(WIDTH // TILE)] for _ in range(HEIGHT // TILE)
    ]
    base = b"".join(
        bytes(value for tile in tile_values[y // TILE] for value in [tile] * TILE)
        for y in range(HEIGHT)
    )
    with tempfile.TemporaryDirectory(dir=output.parent, prefix="optical_flow-raw-") as temp:
        raw = Path(temp) / "translated.gray"
        with raw.open("wb") as file:
            for frame in range(FRAMES):
                shift = DX * frame
                for y in range(HEIGHT):
                    row = base[y * WIDTH : (y + 1) * WIDTH]
                    file.write(bytes([16]) * shift + row[: WIDTH - shift])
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
                f"{WIDTH}x{HEIGHT}",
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
