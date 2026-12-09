#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
import argparse
import json
import math
from pathlib import Path


def validate_kitti_text(text):
    valid = 0
    invalid = []
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip():
            continue
        fields = line.split()
        try:
            if len(fields) != 16:
                raise ValueError("expected a KITTI detection with confidence")
            left, top, right, bottom = map(float, fields[4:8])
            confidence = float(fields[15])
        except (ValueError, IndexError):
            invalid.append(number)
            continue
        if (
            not all(math.isfinite(x) for x in (left, top, right, bottom, confidence))
            or right <= left
            or bottom <= top
            or not 0 <= confidence <= 1
        ):
            invalid.append(number)
            continue
        valid += 1
    return valid, invalid


def validate_directory(path):
    valid = 0
    invalid = []
    files = sorted(Path(path).glob("*.txt"))
    for file in files:
        count, rows = validate_kitti_text(file.read_text(errors="replace"))
        valid += count
        invalid.extend(f"{file.name}:{row}" for row in rows)
    return {
        "files": len(files),
        "valid_detections": valid,
        "invalid_rows": invalid,
        "valid": bool(files) and valid > 0 and not invalid,
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", required=True, choices=("amd", "nvidia"))
    parser.add_argument("--root", required=True, type=Path)
    parser.add_argument("--cell", default="n1_b1_tracker0")
    args = parser.parse_args()
    result = validate_directory(args.root / args.runtime / args.cell / "kitti")
    result["runtime"] = args.runtime
    result["cell"] = args.cell
    path = args.root / args.runtime / args.cell / "metadata-results.json"
    path.write_text(json.dumps(result, indent=2) + "\n")
    print(path)
    print(result)
    raise SystemExit(0 if result["valid"] else 1)


if __name__ == "__main__":
    main()
