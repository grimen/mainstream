#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Contract oracle for the unmodified two-frame lidar inference sample."""

from __future__ import annotations

import re
import sys
from pathlib import Path

DATA = re.compile(
    r"^LIDAR_INFERENCE_DATA stage=(source|filter) frame=(\d+) datamap=(0|1) "
    r"shape=(0|1) points=(\d+) boxes=(\d+) finite=(\d+)$",
    re.MULTILINE,
)
EXPECTED_FRAMES = 2  # shipped lidar_data_list.yaml has exactly two entries
EXPECTED_POINTS = 204800  # shipped infer config's points_num and tensor shape


def assert_run(output: str) -> None:
    rows = [
        (stage, int(frame), int(dm), int(shape), int(points), int(boxes), int(finite))
        for stage, frame, dm, shape, points, boxes, finite in DATA.findall(output)
    ]
    assert len(rows) == 2 * EXPECTED_FRAMES, rows
    for stage in ("source", "filter"):
        selected = [r for r in rows if r[0] == stage]
        assert [r[1] for r in selected] == list(range(EXPECTED_FRAMES)), selected
        assert all(r[2] == 1 and r[3] == 1 and r[4] == EXPECTED_POINTS for r in selected), selected
        if stage == "filter":
            assert sum(r[5] for r in selected) > 0, selected
            assert all(r[6] == r[5] for r in selected), selected
    assert output.count("End of stream") == 1, output
    assert "ERROR from element" not in output, output
    assert "FAIL:" not in output, output


def test_rejects_mocked_count() -> None:
    rows = [
        f"LIDAR_INFERENCE_DATA stage=filter frame={i} datamap=0 shape=0 points=0 boxes=1 finite=1"
        for i in range(EXPECTED_FRAMES)
    ]
    try:
        assert_run("\n".join(rows) + "\nEnd of stream\n")
    except AssertionError:
        return
    raise AssertionError("count without source/datamap accepted")


def test_rejects_nonfinite() -> None:
    rows = []
    for stage in ("source", "filter"):
        rows += [
            f"LIDAR_INFERENCE_DATA stage={stage} frame={i} datamap=1 shape=1 points=204800 "
            f"boxes={1 if stage == 'filter' else 0} finite=0"
            for i in range(EXPECTED_FRAMES)
        ]
    try:
        assert_run("\n".join(rows) + "\nEnd of stream\n")
    except AssertionError:
        return
    raise AssertionError("nonfinite boxes accepted")


def test_rejects_wrong_shape() -> None:
    rows = []
    for stage in ("source", "filter"):
        rows += [
            f"LIDAR_INFERENCE_DATA stage={stage} frame={i} datamap=1 shape=0 points=204800 "
            f"boxes={1 if stage == 'filter' else 0} finite={1 if stage == 'filter' else 0}"
            for i in range(EXPECTED_FRAMES)
        ]
    try:
        assert_run("\n".join(rows) + "\nEnd of stream\n")
    except AssertionError:
        return
    raise AssertionError("wrong XYZI shape accepted")


def main() -> int:
    if len(sys.argv) == 1:
        test_rejects_mocked_count()
        test_rejects_nonfinite()
        test_rejects_wrong_shape()
        print("Lidar inference contract oracle self-check passed")
        return 0
    if len(sys.argv) != 2:
        print("usage: test_contract.py APP_OUTPUT", file=sys.stderr)
        return 2
    assert_run(Path(sys.argv[1]).read_text())
    print("Lidar inference app contract passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
