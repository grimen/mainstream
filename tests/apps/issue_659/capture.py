# SPDX-License-Identifier: Apache-2.0
"""Bodypose payload contract. File bytes must match the serializer return."""

import hashlib
import json
import math
import os
import re
import stat
from pathlib import Path

JOINTS_2D = (
    "nose",
    "neck",
    "right-shoulder",
    "right-elbow",
    "right-hand",
    "left-shoulder",
    "left-elbow",
    "left-hand",
    "right-hip",
    "right-knee",
    "right-foot",
    "left-hip",
    "left-knee",
    "left-foot",
    "right-eye",
    "left-eye",
    "right-ear",
    "left-ear",
)

JOINTS_3D = (
    "pelvis",
    "left-hip",
    "right-hip",
    "torso",
    "left-knee",
    "right-knee",
    "neck",
    "left-ankle",
    "right-ankle",
    "left-big-toe",
    "right-big-toe",
    "left-small-toe",
    "right-small-toe",
    "left-heel",
    "right-heel",
    "nose",
    "left-eye",
    "right-eye",
    "left-ear",
    "right-ear",
    "left-shoulder",
    "right-shoulder",
    "left-elbow",
    "right-elbow",
    "left-wrist",
    "right-wrist",
    "left-pinky-knuckle",
    "right-pinky-knuckle",
    "left-middle-tip",
    "right-middle-tip",
    "left-index-knuckle",
    "right-index-knuckle",
    "left-thumb-tip",
    "right-thumb-tip",
)

PEOPLE_ONNX = (
    "src/apps/reference_apps/deepstream-bodypose-3d/models/peoplenet/"
    "resnet34_peoplenet_int8.onnx"
)
POSE_ONNX = (
    "src/apps/reference_apps/deepstream-bodypose-3d/models/bodypose3dnet/"
    "bodypose3dnet_accuracy.onnx"
)

# Public meta->pose follows the sample: 2 is lifted 3D, 1 is 2.5D.
# Private extMsg keeps the payload file's older key map.
PUBLIC_POSE = {0: ("pose2D", JOINTS_2D, False), 1: ("pose25D", JOINTS_3D, True), 2: ("pose3D", JOINTS_3D, True)}
PRIVATE_POSE = {0: ("pose2D", JOINTS_2D, False), 1: ("pose3D", JOINTS_3D, True), 2: ("pose25D", JOINTS_3D, True)}


def fail(token):
    raise ValueError(token)


def prerequisites(repo):
    repo = Path(repo)
    missing = []
    for rel in (PEOPLE_ONNX, POSE_ONNX):
        path = repo / rel
        if not path.is_file() or path.stat().st_size <= 0:
            missing.append(path)
    if missing:
        for path in missing:
            print(f"MODEL_MISSING {path}")
        print("PREREQUISITES_UNMET")
        return 2
    print("PREREQUISITES_MET")
    return 0


def _read_fresh(path, started_ns):
    if type(started_ns) is not int or started_ns <= 0:
        fail("STALE")
    try:
        fd = os.open(path, os.O_RDONLY | os.O_NOFOLLOW)
        with os.fdopen(fd, "rb") as stream:
            info = os.fstat(stream.fileno())
            if not stat.S_ISREG(info.st_mode) or info.st_nlink != 1:
                fail("HAND_AUTHORED")
            # File timestamps can lag CLOCK_REALTIME by a few milliseconds.
            if info.st_mtime_ns + 50_000_000 < started_ns or info.st_ctime_ns + 50_000_000 < started_ns:
                fail("STALE")
            data = stream.read()
            if len(data) != info.st_size:
                fail("STALE")
    except OSError:
        fail("HAND_AUTHORED")
    return data


def _expected_coord(index, has_z):
    values = [1 + index, 2 + 2 * index]
    if has_z:
        values.append(3 + 3 * index)
    values.append(0.75)
    return values


def _finite_number(value):
    if isinstance(value, bool) or not isinstance(value, (int, float)):
        return False
    return math.isfinite(value)


def _parse_minimal(payload, evidence, key, names, has_z):
    try:
        doc = json.loads(payload)
    except json.JSONDecodeError:
        fail("PARSE_ERROR")
    if doc.get("version") != "4.0" or doc.get("sensorId") != evidence["source_id"]:
        fail("MISSING_SOURCE")
    if doc.get("id") != evidence["frame_id"]:
        fail("MISSING_FRAME")
    objects = doc.get("objects")
    if not isinstance(objects, list):
        fail("PARSE_ERROR")
    tracking = str(evidence["tracking_id"])
    selected = [obj for obj in objects if isinstance(obj, str) and obj.split("|", 1)[0] == tracking]
    if len(selected) != 1:
        fail("MISSING_OBJECT")
    sections = [part for part in selected[0].split("|#|") if part.startswith("pose")]
    if len(sections) != 1:
        return None
    fields = sections[0].split("|")
    if fields[0] != key or fields[-1] != "":
        fail("WRONG_TYPE")
    found = {}
    for entry in fields[1:-1]:
        cells = entry.split(",")
        width = 5 if has_z else 4
        if len(cells) != width:
            fail("PARSE_ERROR")
        name = cells[0]
        try:
            coords = tuple(float(cell) for cell in cells[1:])
        except ValueError:
            fail("NON_FINITE")
        if not all(math.isfinite(c) for c in coords):
            fail("NON_FINITE")
        if name in found or name not in names:
            fail("MISSING_JOINT")
        found[name] = coords
    return found


def _parse_full(payload, evidence, key, names, has_z):
    try:
        doc = json.loads(payload)
    except json.JSONDecodeError:
        fail("PARSE_ERROR")
    sensor = doc.get("sensor") if isinstance(doc.get("sensor"), dict) else None
    if not sensor or sensor.get("id") != evidence["source_id"]:
        fail("MISSING_SOURCE")
    obj = doc.get("object") if isinstance(doc.get("object"), dict) else None
    if not obj or obj.get("id") != str(evidence["tracking_id"]):
        fail("MISSING_OBJECT")
    present = [name for name in ("pose2D", "pose3D", "pose25D") if name in obj]
    if not present:
        return None
    if present != [key]:
        fail("WRONG_TYPE")
    pose = obj[key]
    if not isinstance(pose, dict):
        fail("PARSE_ERROR")
    found = {}
    for name, cell in pose.items():
        if name not in names or not isinstance(cell, dict):
            fail("MISSING_JOINT")
        coords = [cell.get("x"), cell.get("y")]
        if has_z:
            coords.append(cell.get("z"))
        coords.append(cell.get("confidence"))
        if not all(_finite_number(c) for c in coords):
            fail("NON_FINITE")
        found[name] = tuple(float(c) for c in coords)
    return found


def _check_values(found, names, has_z, private_full=False):
    if found is None:
        fail("WRONG_TYPE")
    if len(found) != len(names) or any(name not in found for name in names):
        fail("MISSING_JOINT")
    for index, name in enumerate(names):
        expected = _expected_coord(index, has_z)
        actual = found[name]
        for got, want in zip(actual, expected):
            if private_full:
                if got != float(int(want)):
                    fail("VALUE_MISMATCH")
            elif abs(got - want) > 1e-4:
                fail("VALUE_MISMATCH")


def validate(evidence):
    if not isinstance(evidence, dict):
        fail("PARSE_ERROR")
    if evidence.get("process_exit") != 0:
        fail("EXIT_CODE")
    if evidence.get("bus") != "eos" or evidence.get("eos") is not True:
        fail("ABSENT_EOS")
    if not evidence.get("backend"):
        fail("PARSE_ERROR")
    schema = evidence.get("schema")
    table = PUBLIC_POSE if schema == "public" else PRIVATE_POSE if schema == "private" else None
    if table is None:
        fail("WRONG_TYPE")
    pose_type = evidence.get("pose_type")
    if pose_type not in table:
        fail("WRONG_TYPE")
    key, names, has_z = table[pose_type]
    if evidence.get("count") != len(names):
        fail("WRONG_COUNT")
    nonce = evidence.get("nonce")
    pid = evidence.get("pid")
    if not isinstance(nonce, str) or not isinstance(pid, int) or pid <= 0:
        fail("HAND_AUTHORED")
    if not re.fullmatch(r"[A-Za-z0-9_-]{1,128}", nonce):
        fail("HAND_AUTHORED")
    started = evidence.get("started_ns")
    paths = (evidence.get("file_minimal"), evidence.get("file_full"))
    memories = (evidence.get("memory_minimal"), evidence.get("memory_full"))
    if not all(isinstance(item, str) for item in paths + memories):
        fail("PARSE_ERROR")
    blobs = []
    for seq, path in enumerate(paths):
        base = os.path.basename(path)
        if base != f"{nonce}-{pid}-{seq}.json":
            fail("HAND_AUTHORED")
        blobs.append(_read_fresh(path, started))
    for blob, memory in zip(blobs, memories):
        if blob != memory.encode():
            fail("MISMATCH")
    for memory in memories:
        if re.search(r"(?i)(^|[^A-Za-z])(nan|inf)([^A-Za-z]|$)", memory):
            fail("NON_FINITE")
    minimal = _parse_minimal(memories[0], evidence, key, names, has_z)
    full = _parse_full(memories[1], evidence, key, names, has_z)
    _check_values(minimal, names, has_z, private_full=False)
    _check_values(full, names, has_z, private_full=(schema == "private"))
    if schema == "public":
        for name in names:
            for got, want in zip(minimal[name], full[name]):
                if abs(got - want) > 1e-4:
                    fail("MISMATCH")
    artifacts = evidence.get("artifacts") or []
    if not isinstance(artifacts, list):
        fail("PARSE_ERROR")
    hashed = []
    for path in artifacts:
        if not isinstance(path, str) or not os.path.isfile(path):
            fail("ARTIFACT_MISSING")
        data = Path(path).read_bytes()
        hashed.append({"path": path, "sha256": hashlib.sha256(data).hexdigest()})
    return {"artifacts": hashed}
