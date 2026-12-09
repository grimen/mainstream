#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Same-frame RGBA oracle for the OpenCV blur probe. Metrics are recomputed from the bytes."""
import hashlib
import importlib.util
import json
import math
from pathlib import Path


def sha256(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def clip_box(box, width, height):
    try:
        left = float(box["left"])
        top = float(box["top"])
        bw = float(box["width"])
        bh = float(box["height"])
    except (KeyError, TypeError, ValueError):
        return None
    if not all(math.isfinite(v) for v in (left, top, bw, bh)) or bw <= 0 or bh <= 0:
        return None
    x0 = max(0, min(width, math.floor(left)))
    y0 = max(0, min(height, math.floor(top)))
    x1 = max(0, min(width, math.ceil(left + bw)))
    y1 = max(0, min(height, math.ceil(top + bh)))
    if x1 <= x0 or y1 <= y0:
        return None
    return x0, y0, x1, y1


def _mask(width, height, boxes):
    inside = bytearray(width * height)
    valid = 0
    for box in boxes:
        clipped = clip_box(box, width, height)
        if clipped is None:
            continue
        valid += 1
        x0, y0, x1, y1 = clipped
        for y in range(y0, y1):
            row = y * width
            for x in range(x0, x1):
                inside[row + x] = 1
    return inside, valid


def measure(pre: bytes, post: bytes, width: int, height: int, boxes):
    if width <= 0 or height <= 0:
        raise ValueError("empty frame")
    need = width * height * 4
    if len(pre) != need or len(post) != need:
        raise ValueError("plane size does not match width and height")
    inside, valid = _mask(width, height, boxes)
    if valid == 0:
        raise ValueError("no visible box")
    n_in = sum(inside)
    n_out = width * height - n_in
    if n_in == 0 or n_out == 0:
        raise ValueError("inside and outside regions are both required")

    # Average of per-channel population variances. A flat color is variance 0
    # even when R, G, and B differ from each other.
    def region_var(buf, bit):
        acc = 0.0
        count = n_in if bit else n_out
        means = []
        for c in range(3):
            total = 0.0
            for i, flag in enumerate(inside):
                if flag != bit:
                    continue
                total += buf[i * 4 + c]
            means.append(total / count)
        for c in range(3):
            var = 0.0
            for i, flag in enumerate(inside):
                if flag != bit:
                    continue
                d = buf[i * 4 + c] - means[c]
                var += d * d
            acc += var / count
        return acc / 3.0

    def mean_abs(bit):
        count = n_in if bit else n_out
        total = 0.0
        for i, flag in enumerate(inside):
            if flag != bit:
                continue
            for c in range(3):
                total += abs(int(post[i * 4 + c]) - int(pre[i * 4 + c]))
        return total / (count * 3.0)

    pre_var = region_var(pre, 1)
    post_var = region_var(post, 1)
    if pre_var <= 0:
        raise ValueError("inside region has no texture")
    return {
        "inside_variance_ratio": post_var / pre_var,
        "inside_mean_abs_delta": mean_abs(1),
        "outside_mean_abs_delta": mean_abs(0),
        "n_inside": n_in,
        "n_outside": n_out,
    }


def _num(value):
    return isinstance(value, (int, float)) and not isinstance(value, bool) and math.isfinite(value)


def evaluate(evidence, pre: bytes, post: bytes, manifest):
    errors = []
    if not isinstance(evidence, dict):
        return ["evidence is not an object"]
    if evidence.get("pixel_probe") != "pre-and-post-dsexample-rgba":
        errors.append("missing same-frame pre/post pixel probe")
    if evidence.get("eos") is not True:
        errors.append("no EOS")
    if evidence.get("same_buffer") is not True:
        errors.append("sink and source captures are not the same buffer")
    if evidence.get("opencv_enabled") is not True:
        errors.append("OpenCV-disabled plugin")
    if evidence.get("blur_objects") is not True or evidence.get("full_frame") is not False:
        errors.append("object-only blur configuration not proven")
    if evidence.get("pixel_channel_scale") != 255:
        errors.append("pixel channel scale mismatch; metrics must use raw 0-255 units")
    caps = evidence.get("caps") or ""
    if "RGBA" not in caps:
        errors.append("wrong caps")
    memory = evidence.get("memory_type")
    if manifest.get("memory_type") and memory != manifest["memory_type"]:
        errors.append("wrong memory")
    plugin = evidence.get("plugin") or ""
    if "dsexample" not in Path(plugin).name:
        errors.append("plugin identity is not dsexample")
    boxes = evidence.get("boxes")
    if not isinstance(boxes, list) or not boxes:
        errors.append("empty boxes")
        boxes = []
    for key in ("model_sha256", "media_sha256", "app_sha256", "config_sha256"):
        if key in manifest and evidence.get(key) != manifest[key]:
            errors.append(f"missing hashes" if not evidence.get(key) else f"{key} mismatch")
    if manifest.get("minimum_detected_boxes") is not None:
        if not isinstance(evidence.get("detected_boxes"), int) or evidence["detected_boxes"] < manifest[
            "minimum_detected_boxes"
        ]:
            errors.append("no model-detected box")
    width = evidence.get("width")
    height = evidence.get("height")
    if not isinstance(width, int) or not isinstance(height, int):
        errors.append("missing frame size")
        return errors
    try:
        stats = measure(pre, post, width, height, boxes)
    except ValueError as exc:
        errors.append(str(exc))
        return errors
    if evidence.get("pre_sha256") != sha256(pre) or evidence.get("post_sha256") != sha256(post):
        errors.append("pixel hash does not match the captured planes")
    ratio = stats["inside_variance_ratio"]
    inside = stats["inside_mean_abs_delta"]
    outside = stats["outside_mean_abs_delta"]
    if not _num(ratio) or ratio > manifest["maximum_inside_variance_ratio"]:
        errors.append("inside variance did not drop")
    if not _num(inside) or inside < manifest["minimum_inside_mean_abs_delta"]:
        errors.append("identity output")
    if not _num(outside) or outside > manifest["maximum_outside_mean_abs_delta"]:
        errors.append("altered outside pixels")
    evidence["inside_variance_ratio"] = ratio
    evidence["inside_mean_abs_delta"] = inside
    evidence["outside_mean_abs_delta"] = outside
    owner = Path(__file__).resolve().parents[1] / "opencv_dsexample" / "verify.py"
    if owner.is_file() and manifest.get("owner_manifest"):
        spec = importlib.util.spec_from_file_location("opencv_dsexample_verify", owner)
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        errors.extend(mod.evaluate(manifest["owner_manifest"], evidence))
    return errors
