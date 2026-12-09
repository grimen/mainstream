#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Optical flow app-output oracle from the public optical-flow ABI."""

from __future__ import annotations

import re
import sys
from pathlib import Path

FLOW = re.compile(
    r"^OPTICAL_FLOW_FLOW frame=(\d+) present=(0|1) mean_x=([-\d.]+) "
    r"mean_y=([-\d.]+) samples=(\d+) mem=(cuda_device|other) hip_hits=(-?\d+)$",
    re.MULTILINE,
)
VISUAL = re.compile(r"^OPTICAL_FLOW_VISUAL frame=(\d+) width=(\d+) height=(\d+)$", re.MULTILINE)
EXPECTED_FRAMES = 8
EXPECTED_X = 2.0
EXPECTED_Y = 0.0
TOLERANCE_X = 1.0
TOLERANCE_Y = 0.75
WIDTH = 1280
HEIGHT = 720
MIN_SAMPLES = 100


def assert_run(output: str) -> None:
    flows = [
        (int(f), int(p), float(x), float(y), int(n), m, int(h))
        for f, p, x, y, n, m, h in FLOW.findall(output)
    ]
    visuals = [(int(f), int(w), int(h)) for f, w, h in VISUAL.findall(output)]
    assert len(flows) == EXPECTED_FRAMES, flows
    assert [f for f, *_ in flows] == list(range(EXPECTED_FRAMES)), flows
    assert all(p == 1 for _, p, *_ in flows[1:]), flows
    for _, _, x, y, n, memory, hits in flows[1:]:
        assert memory == "cuda_device", memory
        assert hits > flows[0][6], hits
        assert n >= MIN_SAMPLES, (x, y, n)
        assert abs(x - EXPECTED_X) <= TOLERANCE_X, x
        assert abs(y - EXPECTED_Y) <= TOLERANCE_Y, y
    assert all(flows[i][6] > flows[i - 1][6] for i in range(1, EXPECTED_FRAMES)), flows
    assert len(visuals) == EXPECTED_FRAMES, visuals
    assert [f for f, _, _ in visuals] == list(range(EXPECTED_FRAMES)), visuals
    assert all((w, h) == (WIDTH, HEIGHT) for _, w, h in visuals), visuals
    assert output.count("End of stream") == 1, output
    assert "ERROR from element" not in output, output
    assert "Error: Decodebin did not pick nvidia decoder plugin" not in output, output


def test_rejects_visual_only() -> None:
    output = (
        "\n".join(
            f"OPTICAL_FLOW_VISUAL frame={i} width=1280 height=720" for i in range(EXPECTED_FRAMES)
        )
        + "\nEnd of stream\n"
    )
    try:
        assert_run(output)
    except AssertionError:
        return
    raise AssertionError("visual-only output accepted")


def test_rejects_wrong_direction() -> None:
    output = (
        "\n".join(
            f"OPTICAL_FLOW_FLOW frame={i} present=1 mean_x=-2.0 mean_y=0.0 samples=1000 mem=cuda_device hip_hits={i}"
            for i in range(EXPECTED_FRAMES)
        )
        + "\n"
        + "\n".join(
            f"OPTICAL_FLOW_VISUAL frame={i} width=1280 height=720" for i in range(EXPECTED_FRAMES)
        )
        + "\nEnd of stream\n"
    )
    try:
        assert_run(output)
    except AssertionError:
        return
    raise AssertionError("wrong direction accepted")


def main() -> int:
    if len(sys.argv) == 1:
        test_rejects_visual_only()
        test_rejects_wrong_direction()
        print("Optical flow contract oracle self-check passed")
        return 0
    if len(sys.argv) != 2:
        print("usage: test_contract.py APP_OUTPUT", file=sys.stderr)
        return 2
    assert_run(Path(sys.argv[1]).read_text())
    print("Optical flow app contract passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
