#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Savant detector object JSON.

JSONL, one frame per line. Required fields are frame, and on each object
class_id, label, bbox (left, top, width, height), and confidence.

Timestamp keys are stripped. bbox compares with
math.isclose(rel_tol=1e-4, abs_tol=0.49): observed subpixel variation
on a 640x360 frame matches, and a half-pixel shift does not. confidence
is a score: each side rounds half-up to two decimal places, then
compares exactly. A raw difference of at most 1e-6 also matches so
run-to-run noise can cross a rounding boundary.
Every other field, including frame, class_id, label, object count, and
object order, is exact.

    python3 tools/savant_parity/normalize.py LEFT.jsonl RIGHT.jsonl

Exit 0 when the files match, 1 when they do not.
"""
from __future__ import annotations

import json
import math
import sys
from decimal import Decimal, ROUND_HALF_UP
from pathlib import Path

STRIP_FIELDS = {
    "timestampNs",
    "timestamp",
    "pts",
    "ntpTimestamp",
    "ntp_timestamp",
}
BBOX_FIELDS = {"bbox"}
SCORE_FIELDS = {"confidence"}
REL_TOL = 1e-4
# A rare 0.479 px delta appeared in repeated captures of the same 640×360
# clip with the same model and runtime. Keep the threshold below half a pixel.
BBOX_ABS_TOL = 0.49
SCORE_DECIMALS = 2
SCORE_NOISE_ABS_TOL = 1e-6


def load_jsonl(path: str | Path) -> list:
    rows = []
    with open(path, encoding="utf-8") as fh:
        for line in fh:
            if line.strip():
                rows.append(json.loads(line))
    return rows


def strip_timestamps(value):
    if isinstance(value, dict):
        return {
            key: strip_timestamps(item)
            for key, item in value.items()
            if key not in STRIP_FIELDS
        }
    if isinstance(value, list):
        return [strip_timestamps(item) for item in value]
    return value


def _is_int(value) -> bool:
    return type(value) is int


def _is_number(value) -> bool:
    return type(value) in (int, float)


def schema_errors(records, side: str) -> list[str]:
    errors = []
    if not isinstance(records, list):
        return [f"{side}: expected a list of frames"]
    for index, frame in enumerate(records):
        where = f"{side} record {index}"
        if not isinstance(frame, dict):
            errors.append(f"{where}: frame must be an object")
            continue
        if "frame" not in frame or not _is_int(frame["frame"]):
            errors.append(f"{where}: frame must be an int")
        objects = frame.get("objects")
        if not isinstance(objects, list):
            errors.append(f"{where}: objects must be a list")
            continue
        for obj_index, obj in enumerate(objects):
            obj_where = f"{where} object {obj_index}"
            if not isinstance(obj, dict):
                errors.append(f"{obj_where}: object must be an object")
                continue
            if "class_id" not in obj or not _is_int(obj["class_id"]):
                errors.append(f"{obj_where}: class_id must be an int")
            if "label" not in obj or type(obj["label"]) is not str:
                errors.append(f"{obj_where}: label must be a string")
            bbox = obj.get("bbox")
            if (
                not isinstance(bbox, list)
                or len(bbox) != 4
                or any(not _is_number(item) for item in bbox)
            ):
                errors.append(f"{obj_where}: bbox must be four numbers")
            if "confidence" not in obj or not _is_number(obj["confidence"]):
                errors.append(f"{obj_where}: confidence must be a number")
    return errors


def _round_score(value: float) -> Decimal:
    """Half-up to SCORE_DECIMALS. Confidence is non-negative; the sign is kept."""
    return Decimal(str(value)).quantize(
        Decimal(1).scaleb(-SCORE_DECIMALS), rounding=ROUND_HALF_UP
    )


def _leaf_field(path: str) -> str:
    parts = [
        part
        for part in path.replace("[", ".").replace("]", "").split(".")
        if part and not part.isdigit()
    ]
    return parts[-1] if parts else ""


def _equal(left, right, path: str = "") -> tuple[bool, str]:
    if isinstance(left, dict) and isinstance(right, dict):
        if left.keys() != right.keys():
            return False, path or "."
        for key in left:
            ok, mismatch = _equal(left[key], right[key], f"{path}.{key}")
            if not ok:
                return False, mismatch
        return True, path
    if isinstance(left, list) and isinstance(right, list):
        if len(left) != len(right):
            return False, path or "."
        for index, (item, other) in enumerate(zip(left, right)):
            ok, mismatch = _equal(item, other, f"{path}[{index}]")
            if not ok:
                return False, mismatch
        return True, path
    leaf = _leaf_field(path)
    if _is_number(left) and _is_number(right) and leaf in SCORE_FIELDS:
        same_score = math.isclose(left, right, rel_tol=0.0, abs_tol=SCORE_NOISE_ABS_TOL)
        return same_score or _round_score(left) == _round_score(right), path
    if _is_number(left) and _is_number(right) and leaf in BBOX_FIELDS:
        return math.isclose(float(left), float(right), rel_tol=REL_TOL, abs_tol=BBOX_ABS_TOL), path
    if _is_number(left) and _is_number(right):
        return left == right and type(left) is type(right), path
    return left == right, path


def compare(left, right) -> list[str]:
    errors = schema_errors(left, "left") + schema_errors(right, "right")
    if errors:
        return errors
    ok, path = _equal(strip_timestamps(left), strip_timestamps(right))
    if ok:
        return []
    return [path or "."]


def main(argv: list[str] | None = None) -> int:
    args = list(sys.argv if argv is None else argv)
    if len(args) != 3:
        print(
            "usage: normalize.py LEFT.jsonl RIGHT.jsonl",
            file=sys.stderr,
        )
        return 2
    try:
        left = load_jsonl(args[1])
        right = load_jsonl(args[2])
    except (OSError, json.JSONDecodeError) as exc:
        print(exc, file=sys.stderr)
        return 1
    found = compare(left, right)
    for item in found:
        print(item, file=sys.stderr)
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
