#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Savant detector object JSON. The contract is the Savant object JSON, not normalize.py.

JSONL, one frame per line. Required: frame (int); each object has class_id
(int), label (str), bbox (four numbers), confidence (number). Timestamp keys
are ignored. class_id, label, frame, and per-frame object count are exact.
Object order is exact. On this 640x360 frame, bbox coordinates tolerate
subpixel variation below half a pixel.
Confidence scores match in the same half-up hundredth or when separated by
at most 1e-6. No Savant, pyds, or GStreamer.
"""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
from pathlib import Path

from test_two_run import ids_stable

REPO = Path(__file__).resolve().parents[2]
NORM = REPO / "tools" / "savant_parity" / "normalize.py"

fails = 0


def check(cond: bool, msg: str) -> None:
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1


def obj(**overrides) -> dict:
    rec = {
        "class_id": 0,
        "label": "person",
        "bbox": [10.0, 20.0, 30.0, 40.0],
        "confidence": 0.5,
    }
    rec.update(overrides)
    return rec


def frame(index: int = 0, objects: list | None = None, **extra) -> dict:
    rec = {"frame": index, "objects": [obj()] if objects is None else objects}
    rec.update(extra)
    return rec


def compare(left: list[dict], right: list[dict]) -> int:
    tmp = Path(tempfile.mkdtemp(prefix="savant-json-"))
    left_path = tmp / "left.jsonl"
    right_path = tmp / "right.jsonl"
    for path, rows in ((left_path, left), (right_path, right)):
        path.write_text("".join(json.dumps(row) + "\n" for row in rows), encoding="utf-8")
    proc = subprocess.run(
        [sys.executable, str(NORM), str(left_path), str(right_path)],
        capture_output=True,
        text=True,
    )
    return proc.returncode


def test_identical() -> None:
    rows = [frame()]
    check(compare(rows, rows) == 0, "identical inputs match")


def test_perturbed_bbox() -> None:
    left = [frame()]
    right = [frame(objects=[obj(bbox=[900.0, 20.0, 30.0, 40.0])])]
    check(compare(left, right) == 1, "perturbed bbox fails")


def test_bbox_inside_tolerance() -> None:
    left = [frame()]
    right = [frame(objects=[obj(bbox=[10.0, 20.0, 30.0, 40.0 * (1 + 1e-5)])])]
    check(compare(left, right) == 0, "bbox inside 1e-4 relative matches")


def test_timestamp_only() -> None:
    left = [frame(timestampNs=1, objects=[obj(pts=10)])]
    right = [frame(timestampNs=2, objects=[obj(pts=99, ntpTimestamp=5)])]
    check(compare(left, right) == 0, "timestamp-only difference matches")


def test_class_id() -> None:
    check(compare([frame()], [frame(objects=[obj(class_id=2)])]) == 1, "class_id change fails")


def test_frame_index() -> None:
    check(compare([frame(0)], [frame(1)]) == 1, "frame index change fails")


def test_extra_object() -> None:
    right = [frame(objects=[obj(), obj(class_id=2, label="face")])]
    check(compare([frame()], right) == 1, "extra object fails")


def test_reorder() -> None:
    person = obj()
    face = obj(class_id=2, label="face", confidence=0.2)
    check(
        compare([frame(objects=[person, face])], [frame(objects=[face, person])]) == 1,
        "reordered objects fail",
    )


def test_confidence_inside() -> None:
    right = [frame(objects=[obj(confidence=0.5 * (1 + 5e-5))])]
    check(compare([frame()], right) == 0, "confidence inside one hundredth matches")


def test_confidence_cross_hardware() -> None:
    """Worst official-pair scores, 0.271160 vs 0.270448, are the same hundredth."""
    left = [frame(objects=[obj(confidence=0.27116045355796814)])]
    right = [frame(objects=[obj(confidence=0.2704484164714813)])]
    check(compare(left, right) == 0, "cross-hardware score noise matches")


def test_confidence_half_up() -> None:
    low = [frame(objects=[obj(confidence=0.504)])]
    high = [frame(objects=[obj(confidence=0.505)])]
    check(compare(low, high) == 1, "half-up boundary is the next hundredth")
    low = [frame(objects=[obj(confidence=0.574)])]
    high = [frame(objects=[obj(confidence=0.575)])]
    check(compare(low, high) == 1, "binary float representation does not round half down")


def test_confidence_outside() -> None:
    right = [frame(objects=[obj(confidence=0.51)])]
    check(compare([frame()], right) == 1, "one hundredth of confidence fails")


def test_confidence_boundary_noise() -> None:
    for low, high in (
        (0.4749997556209564, 0.4750005304813385),
        (0.4849998652935028, 0.4850005805492401),
    ):
        left = [frame(objects=[obj(confidence=low)])]
        right = [frame(objects=[obj(confidence=high)])]
        check(compare(left, right) == 0, "observed rounding-boundary noise matches")
    left = [frame(objects=[obj(confidence=0.484999)])]
    right = [frame(objects=[obj(confidence=0.485001)])]
    check(compare(left, right) == 1, "larger boundary crossing still fails")


def test_bbox_hardware_noise() -> None:
    """0.003 px of car width is below what a person can see."""
    left = [
        frame(
            objects=[
                obj(
                    bbox=[478.922, 82.411, 15.647858, 15.098038],
                    confidence=0.2704484164714813,
                )
            ]
        )
    ]
    right = [
        frame(
            objects=[
                obj(
                    bbox=[478.922, 82.411, 15.644653, 15.098038],
                    confidence=0.27116045355796814,
                )
            ]
        )
    ]
    check(compare(left, right) == 0, "hundredths of a pixel match")


def test_bbox_full_clip_noise() -> None:
    left = [frame(objects=[obj(bbox=[214.136841, 42.668152, 19.252869, 17.447861])])]
    right = [frame(objects=[obj(bbox=[214.329224, 43.055115, 19.322999, 16.968643])])]
    check(compare(left, right) == 0, "observed full-clip subpixel variation matches")


def test_bbox_visible_shift() -> None:
    for width in (30.495, 30.5):
        right = [frame(objects=[obj(bbox=[10.0, 20.0, width, 40.0])])]
        check(compare([frame()], right) == 1, "box shifts above 0.49 px fail")


def test_extra_field() -> None:
    check(
        compare([frame(source_id="a")], [frame(source_id="b")]) == 1,
        "non-timestamp field difference fails",
    )


def test_missing_class_id() -> None:
    broken = obj()
    del broken["class_id"]
    check(compare([frame()], [frame(objects=[broken])]) == 1, "missing class_id fails")


def test_console_projection() -> None:
    """Console Meta JSON becomes the schema the normalizer compares."""
    import importlib.util

    spec = importlib.util.spec_from_file_location(
        "console_json", REPO / "tools" / "savant_parity" / "console_json.py"
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    text = """
objects:
  - class_id: 0
    label: person
  - class_id: 2
    label: car
"""
    mapping = module.class_map_from_module(text)
    check(mapping == {"person": 0, "car": 2}, f"module class map {mapping}")
    raw = (
        'Meta: {"objects":[{"namespace":"detector","label":"person",'
        '"confidence":0.5,"detection_box":{"xc":10,"yc":20,"width":4,"height":6},'
        '"pts":1,"id":9}],"pts":7}.\n'
    )
    rows = module.project_log(raw + raw, mapping, "detector")
    check(len(rows) == 2, "two Meta blocks become two frames")
    check(rows[0]["frame"] == 0 and rows[1]["frame"] == 1, "frame index follows emission order")
    projected = rows[0]["objects"][0]
    check(projected["class_id"] == 0, "person class id comes from the module")
    check(
        projected["bbox"] == [8.0, 17.0, 4.0, 6.0],
        f"center box becomes left/top {projected['bbox']}",
    )
    check("pts" not in projected and "id" not in projected, "timestamps and ids are not copied")
    check(
        compare(rows, module.project_log(raw + raw, mapping, "detector")) == 0,
        "repeat projection matches",
    )
    tracked = raw.replace('"id":9', '"id":9,"track_id":7')
    tracked_rows = module.project_log(tracked, mapping, "detector", include_track_id=True)
    check(tracked_rows[0]["objects"][0]["track_id"] == 7, "track_id is kept when requested")
    with_primary = (
        'Meta: {"objects":['
        '{"namespace":"auto","label":"frame","confidence":1.0,'
        '"detection_box":{"xc":1,"yc":1,"width":2,"height":2},"track_id":1},'
        '{"namespace":"detector","label":"person","confidence":0.5,'
        '"detection_box":{"xc":10,"yc":20,"width":4,"height":6},"track_id":2}'
        "]}.\n"
    )
    only_detector = module.project_log(with_primary, mapping, "detector", include_track_id=True)
    check(len(only_detector[0]["objects"]) == 1, "full-frame primary is not a module object")
    check(only_detector[0]["objects"][0]["track_id"] == 2, "detector track id remains")


def test_tracker_identity() -> None:
    first = obj(track_id=1)
    leaving = obj(track_id=2, bbox=[100, 0, 30, 40])
    entering = obj(track_id=3, bbox=[200, 0, 30, 40])
    moved = obj(track_id=1, bbox=[12, 20, 30, 40])

    def compare(*frames: list[dict]) -> str:
        return ids_stable([{"frame": i, "objects": objects} for i, objects in enumerate(frames)])

    check(not compare([first, leaving], [entering, moved]), "track survives object turnover")
    check("changed" in compare([first], [dict(moved, track_id=4)]), "visible ID switch fails")
    check("duplicate" in compare([first, first], [moved]), "duplicate frame ID fails")
    check("no unambiguous" in compare([leaving], [entering]), "requires a positive tracking match")
    check(
        not compare(
            [first, leaving],
            [moved, obj(track_id=4, bbox=[100, 0, 30, 40]), obj(track_id=5, bbox=[101, 0, 30, 40])],
        ),
        "overlapping alternatives do not make a confirmed switch",
    )


def main() -> int:
    test_identical()
    test_perturbed_bbox()
    test_bbox_inside_tolerance()
    test_timestamp_only()
    test_class_id()
    test_frame_index()
    test_extra_object()
    test_reorder()
    test_confidence_inside()
    test_confidence_cross_hardware()
    test_confidence_half_up()
    test_confidence_outside()
    test_confidence_boundary_noise()
    test_bbox_hardware_noise()
    test_bbox_full_clip_noise()
    test_bbox_visible_shift()
    test_extra_field()
    test_missing_class_id()
    test_console_projection()
    test_tracker_identity()
    if fails:
        print(f"{fails} failed", file=sys.stderr)
        return 1
    print("savant object JSON tests passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
