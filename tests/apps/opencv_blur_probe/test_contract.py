#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""CPU contract: the pixel oracle rejects identity and broken provenance."""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from verify_evidence import evaluate, measure, sha256


W, H = 32, 24
BOX = {"class_id": 0, "confidence": 0.9, "left": 4, "top": 4, "width": 16, "height": 12}
HASH = "ab" * 32


def frame(fill_inside, fill_outside=20):
    raw = bytearray(W * H * 4)
    for y in range(H):
        for x in range(W):
            i = (y * W + x) * 4
            inside = 4 <= x < 20 and 4 <= y < 16
            if inside:
                value = fill_inside(x, y)
            else:
                value = fill_outside
            raw[i : i + 3] = bytes((value, value, value))
            raw[i + 3] = 255
    return bytes(raw)


def checker(x, y):
    return 255 if ((x // 2) + (y // 2)) % 2 else 0


def evidence_for(pre, post, **over):
    body = {
        "pixel_probe": "pre-and-post-dsexample-rgba",
        "same_buffer": True,
        "pts": 1,
        "buffer_cookie": "0x1",
        "frame_num": 1,
        "source_id": 0,
        "width": W,
        "height": H,
        "pixel_channel_scale": 255,
        "caps": "video/x-raw, format=(string)RGBA",
        "memory_type": "system",
        "opencv_enabled": True,
        "blur_objects": True,
        "full_frame": False,
        "plugin": "/build/gst-plugins/gstdsexample.so",
        "frames": 1,
        "detected_boxes": 1,
        "eos": True,
        "boxes": [BOX],
        "pre_sha256": sha256(pre),
        "post_sha256": sha256(post),
        "model_sha256": HASH,
        "media_sha256": HASH,
        "app_sha256": HASH,
        "config_sha256": HASH,
    }
    body.update(over)
    return body


MANIFEST = {
    "maximum_inside_variance_ratio": 0.25,
    "minimum_inside_mean_abs_delta": 20,
    "maximum_outside_mean_abs_delta": 0.5,
    "memory_type": "system",
    "minimum_detected_boxes": 1,
    "model_sha256": HASH,
    "media_sha256": HASH,
    "app_sha256": HASH,
    "config_sha256": HASH,
}


def blur_inside(pre):
    post = bytearray(pre)
    for y in range(4, 16):
        for x in range(4, 20):
            i = (y * W + x) * 4
            post[i : i + 3] = bytes((100, 100, 100))
    return bytes(post)


def expect_fail(name, ev, pre, post, needle):
    errors = evaluate(json.loads(json.dumps(ev)), pre, post, dict(MANIFEST))
    if not any(needle in err for err in errors):
        raise SystemExit(f"{name}: expected {needle!r} in {errors}")


def main():
    pre = frame(checker)
    post = blur_inside(pre)
    stats = measure(pre, post, W, H, [BOX])
    if stats["inside_variance_ratio"] > 0.01:
        raise SystemExit(f"synthetic blur did not collapse variance: {stats}")
    if stats["outside_mean_abs_delta"] != 0:
        raise SystemExit(f"synthetic outside moved: {stats}")
    errors = evaluate(evidence_for(pre, post), pre, post, dict(MANIFEST))
    if errors:
        raise SystemExit("positive fixture rejected: " + "; ".join(errors))

    expect_fail("identity", evidence_for(pre, pre), pre, pre, "identity")
    dirty = bytearray(post)
    for y in range(H):
        for x in range(W):
            if not (4 <= x < 20 and 4 <= y < 16):
                i = (y * W + x) * 4
                dirty[i : i + 3] = bytes((0, 0, 0))
    dirty = bytes(dirty)
    expect_fail("outside", evidence_for(pre, dirty), pre, dirty, "outside")
    expect_fail("eos", evidence_for(pre, post, eos=False), pre, post, "EOS")
    expect_fail("buffer", evidence_for(pre, post, same_buffer=False), pre, post, "same buffer")
    expect_fail("boxes", evidence_for(pre, post, boxes=[]), pre, post, "empty boxes")
    expect_fail("caps", evidence_for(pre, post, caps="video/x-raw, format=(string)NV12"), pre, post, "caps")
    expect_fail("memory", evidence_for(pre, post, memory_type="VAMemory"), pre, post, "memory")
    expect_fail("opencv", evidence_for(pre, post, opencv_enabled=False), pre, post, "OpenCV")
    expect_fail("hash", evidence_for(pre, post, model_sha256=""), pre, post, "hash")
    alpha = bytearray(pre)
    for y in range(4, 16):
        for x in range(4, 20):
            alpha[(y * W + x) * 4 + 3] = 10
    alpha = bytes(alpha)
    expect_fail("alpha", evidence_for(pre, alpha), pre, alpha, "identity")
    # Clipped box: only the on-frame part is inside, and that part still blurs.
    clipped = {"class_id": 0, "confidence": 1, "left": -8, "top": -6, "width": 16, "height": 14}
    pre_c = frame(checker)
    post_c = bytearray(pre_c)
    for y in range(0, 8):
        for x in range(0, 8):
            post_c[(y * W + x) * 4 : (y * W + x) * 4 + 3] = bytes((80, 80, 80))
    post_c = bytes(post_c)
    errors = evaluate(
        evidence_for(pre_c, post_c, boxes=[clipped]),
        pre_c,
        post_c,
        dict(MANIFEST),
    )
    if errors:
        raise SystemExit("clipped box rejected: " + "; ".join(errors))
    print("opencv_blur_probe_contract: ok")


if __name__ == "__main__":
    main()
