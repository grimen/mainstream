#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Generate a deterministic 40-frame walking silhouette, without device use."""

from __future__ import annotations

import subprocess
from pathlib import Path

WIDTH, HEIGHT, FRAMES, FPS = 320, 180, 40, 8


def fill(image: bytearray, x0: int, y0: int, x1: int, y1: int, color: bytes) -> None:
    for y in range(max(0, y0), min(HEIGHT, y1)):
        for x in range(max(0, x0), min(WIDTH, x1)):
            offset = (y * WIDTH + x) * 3
            image[offset : offset + 3] = color


def main() -> None:
    output = Path(__file__).with_name("walk_silhouette_40.mp4")
    ffmpeg = subprocess.Popen(
        [
            "ffmpeg",
            "-hide_banner",
            "-loglevel",
            "error",
            "-y",
            "-f",
            "rawvideo",
            "-pixel_format",
            "rgb24",
            "-video_size",
            f"{WIDTH}x{HEIGHT}",
            "-framerate",
            str(FPS),
            "-i",
            "-",
            "-an",
            "-c:v",
            "libx264",
            "-threads",
            "1",
            "-preset",
            "ultrafast",
            "-crf",
            "16",
            "-bf",
            "0",
            "-g",
            str(FRAMES),
            "-pix_fmt",
            "yuv420p",
            "-movflags",
            "+faststart",
            str(output),
        ],
        stdin=subprocess.PIPE,
    )
    assert ffmpeg.stdin is not None
    for frame in range(FRAMES):
        image = bytearray(bytes((225, 231, 238)) * (WIDTH * HEIGHT))
        fill(image, 0, 145, WIDTH, HEIGHT, bytes((83, 105, 76)))
        x = 62 + frame * 4
        stride = frame % 8
        fill(image, x - 8, 55, x + 8, 72, bytes((58, 46, 44)))  # head
        fill(image, x - 11, 72, x + 11, 117, bytes((33, 62, 115)))  # torso
        fill(image, x - 20, 78 + stride, x - 10, 105, bytes((58, 46, 44)))
        fill(image, x + 10, 79, x + 20, 103 + stride, bytes((58, 46, 44)))
        fill(image, x - 10 - stride, 117, x - 1, 147, bytes((40, 40, 40)))
        fill(image, x + 1, 117, x + 10 + stride, 147, bytes((40, 40, 40)))
        ffmpeg.stdin.write(image)
    ffmpeg.stdin.close()
    if ffmpeg.wait() != 0:
        raise RuntimeError("ffmpeg failed")
    print(output)


if __name__ == "__main__":
    main()
