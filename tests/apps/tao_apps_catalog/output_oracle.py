# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import math
import re
import struct
from pathlib import Path


def parse_kitti(directory):
    detections = []
    for path in sorted(Path(directory).glob("*.txt")):
        for line in path.read_text().splitlines():
            fields = line.split()
            if len(fields) < 8:
                continue
            try:
                left, top, right, bottom = map(float, fields[4:8])
            except ValueError as error:
                raise AssertionError(f"non-numeric KITTI detection: {line}") from error
            if not all(math.isfinite(value) for value in (left, top, right, bottom)):
                raise AssertionError(f"non-finite KITTI detection: {line}")
            if right <= left or bottom <= top:
                raise AssertionError(f"invalid KITTI rectangle: {line}")
            detections.append((fields[0], left, top, right, bottom))
    return detections


def validate_result(spec, completed, app_output, evidence):
    if not completed:
        raise AssertionError("application failed; stale output is not acceptance")
    if "ERROR from element" in app_output or "Traceback (most recent call last)" in app_output:
        raise AssertionError("application reported an error")

    oracle = spec["oracle"]
    if oracle == "plate":
        plates = re.findall(r"Plate License (\S+)", app_output)
        if spec["expected"] not in plates:
            raise AssertionError(f"expected plate {spec['expected']}, got {plates}")
        frames = re.findall(
            r"Frame Number = \d+ Vehicle Count = \d+ Person Count = \d+", app_output
        )
        if len(frames) < 8:
            raise AssertionError("fewer than eight LPR frames reached the metadata probe")
        return {"plates": len(plates), "frames": len(frames)}

    if oracle == "kitti":
        detections = parse_kitti(evidence["kitti_dir"])
        if len(detections) < 8:
            raise AssertionError("fewer than eight KITTI detections")
        if not any(label == spec["expected"] for label, *_ in detections):
            raise AssertionError(f"expected {spec['expected']} detections")
        return {"detections": len(detections)}

    if oracle == "tensor":
        root = Path(evidence["tensor_dir"])
        layer = spec.get("tensor_layer", "*")
        first = list(
            root.glob(f"gstnvdsinfer_uid-*_layer-{layer}_batch-0000000000_batchsize-01.bin")
        )
        if len(first) != 1:
            raise AssertionError(
                f"expected one first-batch tensor, got {[path.name for path in first]}"
            )
        expected = spec["expected_values"]
        payload = first[0].read_bytes()
        if len(payload) != len(expected) * 4:
            raise AssertionError("tensor byte count does not match the model output")
        values = struct.unpack(f"<{len(expected)}f", payload)
        if not all(math.isfinite(value) for value in values):
            raise AssertionError("tensor contains non-finite values")
        if any(abs(actual - wanted) > 1e-4 for actual, wanted in zip(values, expected)):
            raise AssertionError(f"tensor values {values} do not match {expected}")
        batches = list(root.glob(f"gstnvdsinfer_uid-*_layer-{layer}_batch-*_batchsize-01.bin"))
        required = spec.get("tensor_batches", 8)
        if len(batches) < required:
            raise AssertionError(f"fewer than {required} batches produced tensor output")
        best = max(range(len(values)), key=values.__getitem__)
        label = spec["labels"][best]
        if label != spec["expected"]:
            raise AssertionError(f"expected class {spec['expected']}, got {label}")
        return {"label": label, "tensor_batches": len(batches)}

    if oracle == "mask":
        coverage = evidence.get("mask_coverage")
        if coverage is None or not math.isfinite(coverage):
            raise AssertionError("saved mask is missing or invalid")
        if abs(coverage - spec["expected"]) > 0.02:
            raise AssertionError(f"mask coverage {coverage} does not match {spec['expected']}")
        return {"mask_coverage": coverage}

    if oracle == "video":
        video = evidence.get("video") or {}
        if video.get("codec_type") != "video":
            raise AssertionError("rendered output has no video stream")
        if int(video.get("width", 0)) <= 0 or int(video.get("height", 0)) <= 0:
            raise AssertionError("rendered output has invalid dimensions")
        if int(video.get("nb_read_frames", 0)) < 8:
            raise AssertionError("rendered output has fewer than eight decodable frames")
        if evidence.get("ssim", 0.0) < spec.get("ssim_min", 0.85):
            raise AssertionError("rendered output does not match its application-specific golden")
        return {"frames": int(video["nb_read_frames"]), "ssim": evidence["ssim"]}

    raise AssertionError(f"unknown oracle {oracle}")
