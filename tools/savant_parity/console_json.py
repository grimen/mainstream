#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Project Savant console-sink frames onto the #788 object JSON.

The console sink prints one pretty-printed video frame after ``Meta: ``.
That object carries ``detection_box`` as a center point plus size, a label,
and a namespace. The parity schema wants ``frame``, ``class_id``, ``label``,
``bbox`` as left/top/width/height, and ``confidence``. Timestamps and ids
are left out so the normalizer's exact-key compare does not see them.
"""
from __future__ import annotations

import json


def class_map_from_module(text: str) -> dict[str, int]:
    """Read ``class_id`` / ``label`` pairs from a Savant module YAML.

    Only those two keys are used. Other YAML structure is ignored.
    """
    mapping: dict[str, int] = {}
    class_id: int | None = None
    for raw in text.splitlines():
        line = raw.strip()
        if line.startswith("- "):
            line = line[2:].strip()
        if line.startswith("class_id:"):
            class_id = int(line.split(":", 1)[1].strip())
        elif line.startswith("label:") and class_id is not None:
            label = line.split(":", 1)[1].strip().strip("'\"")
            mapping[label] = class_id
            class_id = None
    return mapping


def extract_metas(text: str) -> list:
    """Return every JSON object that follows a ``Meta: `` marker."""
    metas = []
    decoder = json.JSONDecoder()
    pos = 0
    marker = "Meta: "
    while True:
        found = text.find(marker, pos)
        if found < 0:
            break
        start = text.find("{", found + len(marker))
        if start < 0:
            break
        meta, consumed = decoder.raw_decode(text[start:])
        metas.append(meta)
        pos = start + consumed
    return metas


def project_records(
    metas: list,
    class_by_label: dict[str, int],
    namespace: str,
    include_track_id: bool = False,
) -> list[dict]:
    """Map console frames to JSONL records in emission order."""
    records = []
    for index, meta in enumerate(metas):
        if not isinstance(meta, dict):
            raise ValueError(f"frame {index}: meta is not an object")
        raw_objects = meta.get("objects")
        if not isinstance(raw_objects, list):
            raise ValueError(f"frame {index}: objects is not a list")
        objects = []
        for obj_index, obj in enumerate(raw_objects):
            if not isinstance(obj, dict):
                raise ValueError(f"frame {index} object {obj_index}: not an object")
            # Savant inserts a full-frame primary (namespace "auto", label
            # "frame") so a secondary detector has something to operate on.
            # The module's objects are the requested namespace.
            got_ns = obj.get("namespace")
            if got_ns != namespace:
                continue
            label = obj.get("label")
            if type(label) is not str or label not in class_by_label:
                raise ValueError(f"frame {index} object {obj_index}: label {label!r} is not in the module")
            box = obj.get("detection_box")
            if not isinstance(box, dict):
                raise ValueError(f"frame {index} object {obj_index}: detection_box missing")
            width = float(box["width"])
            height = float(box["height"])
            projected = {
                "class_id": class_by_label[label],
                "label": label,
                "bbox": [float(box["xc"]) - width / 2.0, float(box["yc"]) - height / 2.0, width, height],
                "confidence": float(obj["confidence"]),
            }
            if include_track_id:
                track_id = obj.get("track_id")
                if type(track_id) is not int:
                    raise ValueError(
                        f"frame {index} object {obj_index}: track_id {track_id!r} is not an int"
                    )
                projected["track_id"] = track_id
            objects.append(projected)
        records.append({"frame": index, "objects": objects})
    return records


def project_log(
    text: str,
    class_by_label: dict[str, int],
    namespace: str,
    include_track_id: bool = False,
) -> list[dict]:
    return project_records(
        extract_metas(text), class_by_label, namespace, include_track_id=include_track_id
    )
