#!/usr/bin/env python3
"""Independent contract oracle for the unmodified can-orientation sample."""

import argparse
import json
import math
import re
from pathlib import Path


def angular_error(actual, expected):
    return abs((actual - expected + 90.0) % 180.0 - 90.0)


def check(manifest, capture, stdout):
    text = Path(stdout).read_text()
    assert "End of stream" in text, "sample did not reach EOS"
    assert "ERROR from element" not in text, "pipeline error"
    records = [json.loads(line) for line in Path(capture).read_text().splitlines() if line]
    assert len(records) == len(manifest["frames"]), "missing or extra output frame"
    for expected, record in zip(manifest["frames"], records, strict=True):
        assert record["frame"] == expected["index"], "frame order mismatch"
        angle = record.get("angle_deg")
        assert isinstance(angle, (int, float)) and math.isfinite(angle), "non-finite orientation"
        assert angular_error(angle, expected["angle_deg"]) <= manifest["tolerance_deg"], (
            f"frame {record['frame']} orientation outside tolerance"
        )
        labels = record.get("display_labels") or []
        assert labels, f"frame {record['frame']} missing display meta"
        match = re.fullmatch(r"yaw: (-?\d+(?:\.\d+)?)", labels[0])
        assert match, f"frame {record['frame']} missing yaw display text"
        assert abs(float(match.group(1)) - angle) <= 0.001, "display yaw does not match result meta"


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("manifest", type=Path)
    parser.add_argument("capture", type=Path)
    parser.add_argument("stdout", type=Path)
    args = parser.parse_args()
    check(json.loads(args.manifest.read_text()), args.capture, args.stdout)


if __name__ == "__main__":
    main()
