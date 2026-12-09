#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Independent temporal-action acceptance oracle from the open 32-frame config."""

from __future__ import annotations

import re
import sys
from pathlib import Path

VARIANTS = ("cpp", "flow", "pipeline")
SOURCES = frozenset(range(4))
WINDOW = 32
SHAPE = "4,3,32,224,224"
ACTION = "walk"
TENSOR = re.compile(r"^SERVICEMAKER_ACTION_3D_TENSOR variant=(\w+) frame=(\d+) roi=(\d+) shape=([\d,]+)$", re.M)
LABEL = re.compile(r"^SERVICEMAKER_ACTION_3D_LABEL variant=(\w+) frame=(\d+) roi=(\d+) label=([a-z_]+)$", re.M)
EOS = re.compile(r"^SERVICEMAKER_ACTION_3D_EOS variant=(\w+)$", re.M)


def assert_variant(variant: str, log: str) -> dict[int, str]:
    assert variant in VARIANTS
    tensors = [
        (name, int(frame), int(roi), shape) for name, frame, roi, shape in TENSOR.findall(log)
    ]
    labels = [(name, int(frame), int(roi), label) for name, frame, roi, label in LABEL.findall(log)]
    assert all(name == variant for name, _, _, _ in tensors + labels), variant
    full_tensors = [row for row in tensors if row[1] >= WINDOW - 1]
    full_labels = [row for row in labels if row[1] >= WINDOW - 1]
    assert full_tensors and full_labels, (variant, "missing full-window tensor/label evidence")
    assert all(shape == SHAPE for _, _, _, shape in full_tensors), full_tensors
    assert {roi for _, _, roi, _ in full_tensors} == SOURCES, full_tensors
    assert {roi for _, _, roi, _ in full_labels} == SOURCES, full_labels
    assert all(label == ACTION for _, _, _, label in full_labels), full_labels
    assert EOS.findall(log) == [variant]
    assert "ERROR" not in log and "Traceback" not in log
    return {roi: label for _, _, roi, label in full_labels}


def assert_all(logs: dict[str, str]) -> None:
    assert set(logs) == set(VARIANTS), logs.keys()
    results = [assert_variant(variant, logs[variant]) for variant in VARIANTS]
    assert results[0] == results[1] == results[2]


def self_check() -> None:
    def good(variant: str) -> str:
        rows = []
        for roi in SOURCES:
            rows.append(f"SERVICEMAKER_ACTION_3D_TENSOR variant={variant} frame=31 roi={roi} shape={SHAPE}")
            rows.append(f"SERVICEMAKER_ACTION_3D_LABEL variant={variant} frame=31 roi={roi} label={ACTION}")
        return "\n".join(rows + [f"SERVICEMAKER_ACTION_3D_EOS variant={variant}"])

    logs = {name: good(name) for name in VARIANTS}
    assert_all(logs)
    mutants = (
        {
            "cpp": logs["cpp"].replace(SHAPE, "4,3,16,224,224", 1),
            **{k: v for k, v in logs.items() if k != "cpp"},
        },
        {
            "flow": logs["flow"].replace("label=walk", "label=run", 1),
            **{k: v for k, v in logs.items() if k != "flow"},
        },
        {
            "pipeline": logs["pipeline"].replace("frame=31", "frame=30"),
            **{k: v for k, v in logs.items() if k != "pipeline"},
        },
        {
            "cpp": logs["cpp"].replace("SERVICEMAKER_ACTION_3D_EOS variant=cpp", ""),
            **{k: v for k, v in logs.items() if k != "cpp"},
        },
    )
    for mutant in mutants:
        try:
            assert_all(mutant)
        except AssertionError:
            continue
        raise AssertionError("temporal action mutation accepted")
    try:
        assert_all({"cpp": logs["cpp"]})
    except AssertionError:
        pass
    else:
        raise AssertionError("one variant accepted as all three")


def main() -> int:
    if len(sys.argv) == 1:
        self_check()
        print("Service Maker 3D action temporal action oracle self-check passed")
        return 0
    if len(sys.argv) != 4:
        print("usage: test_contract.py CPP_LOG FLOW_LOG PIPELINE_LOG", file=sys.stderr)
        return 2
    assert_all({name: Path(path).read_text() for name, path in zip(VARIANTS, sys.argv[1:])})
    print("Service Maker 3D action three-variant action contract passed")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
