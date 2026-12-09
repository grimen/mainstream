#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Independent parser/oracle for the documented SV3DT terminated-track dump."""

import argparse
import collections
import math
import pathlib
import sys


def finite(value: str, field: str) -> float:
    parsed = float(value)
    if not math.isfinite(parsed):
        raise AssertionError(f"{field} must be finite, got {value!r}")
    return parsed


def parse_hull(value: str, line_number: int, minimum_points: int) -> list[tuple[int, int]]:
    parts = value.split("|")
    if len(parts) % 2 != 0:
        raise AssertionError(f"line {line_number}: convex hull needs x/y pairs")
    if len(parts) < minimum_points * 2:
        raise AssertionError(
            f"line {line_number}: convex hull needs at least {minimum_points} points"
        )
    points = []
    for index in range(0, len(parts), 2):
        try:
            x_value = int(parts[index])
            y_value = int(parts[index + 1])
        except ValueError as error:
            raise AssertionError(f"line {line_number}: non-integer convex hull point") from error
        points.append((x_value, y_value))
    return points


def verify(path: pathlib.Path, minimum_track_frames: int, minimum_hull_points: int) -> None:
    by_id: dict[int, set[int]] = collections.defaultdict(set)
    record_count = 0
    for line_number, raw_line in enumerate(path.read_text().splitlines(), start=1):
        line = raw_line.strip()
        if not line or line.startswith("#"):
            continue
        fields = [field.strip() for field in line.split(",")]
        if len(fields) != 16:
            raise AssertionError(
                f"line {line_number}: 2D-only or malformed record has {len(fields)} fields, expected 16"
            )
        try:
            frame_number = int(fields[0])
            tracking_id = int(fields[1])
        except ValueError as error:
            raise AssertionError(f"line {line_number}: invalid frame or tracking ID") from error
        if frame_number < 1 or tracking_id < 0:
            raise AssertionError(f"line {line_number}: frame and tracking ID must be non-negative")

        bbox = [finite(fields[index], f"line {line_number} bbox") for index in range(2, 6)]
        if bbox[2] <= 0 or bbox[3] <= 0:
            raise AssertionError(f"line {line_number}: bbox width/height must be positive")
        finite(fields[6], f"line {line_number} confidence")
        finite(fields[7], f"line {line_number} foot world X")
        finite(fields[8], f"line {line_number} foot world Y")
        try:
            class_id = int(fields[10])
            int(fields[11])
        except ValueError as error:
            raise AssertionError(f"line {line_number}: invalid class or tracker state") from error
        if class_id != 0:
            raise AssertionError(f"line {line_number}: expected tracked person class 0")
        finite(fields[12], f"line {line_number} visibility")
        finite(fields[13], f"line {line_number} foot image X")
        finite(fields[14], f"line {line_number} foot image Y")
        parse_hull(fields[15], line_number, minimum_hull_points)
        by_id[tracking_id].add(frame_number)
        record_count += 1

    if record_count == 0:
        raise AssertionError("track dump contains no 3D person records")
    persistent = {
        tracking_id: frames
        for tracking_id, frames in by_id.items()
        if len(frames) >= minimum_track_frames
    }
    if not persistent:
        raise AssertionError(
            f"no tracking ID persists for at least {minimum_track_frames} distinct frames"
        )


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("track_dump", type=pathlib.Path)
    parser.add_argument("--minimum-track-frames", type=int, default=3)
    parser.add_argument("--minimum-hull-points", type=int, default=3)
    args = parser.parse_args()
    try:
        verify(args.track_dump, args.minimum_track_frames, args.minimum_hull_points)
    except (AssertionError, OSError, ValueError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    print("PASS: persistent IDs have finite 3D foot positions and convex hulls")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
