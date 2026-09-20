#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Fallback packed NV12: nvinfer_e2e paint_pattern (head/torso/ball) + limbs.

Primary YOLO clip is person_clip.jpg — unmodified test1 only counts class_id
0/2, and this geometric figure is not labeled person/car by yolo11n.
"""
from __future__ import annotations

import sys


def _fill_y(y: bytearray, w: int, x0: int, y0: int, x1: int, y1: int, val: int) -> None:
    x0 = max(0, x0)
    y0 = max(0, y0)
    x1 = min(w, x1)
    if x1 <= x0 or y1 <= y0:
        return
    row = bytes([val]) * (x1 - x0)
    for r in range(y0, y1):
        o = r * w + x0
        y[o : o + (x1 - x0)] = row


def _fill_uv(uv: bytearray, w: int, x0: int, y0: int, x1: int, y1: int, u: int, v: int) -> None:
    x0 = max(0, x0) & ~1
    y0 = max(0, y0) & ~1
    x1 = min(w, x1)
    pair = bytes([u, v])
    for r in range(y0, y1, 2):
        uoff = (r // 2) * w
        c = x0
        while c + 1 < x1:
            uv[uoff + c : uoff + c + 2] = pair
            c += 2


def _disk(
    y: bytearray,
    uv: bytearray,
    w: int,
    h: int,
    cx: int,
    cy: int,
    rad: int,
    yv: int,
    u: int,
    v: int,
) -> None:
    r2 = rad * rad
    x0 = max(0, cx - rad)
    y0 = max(0, cy - rad)
    x1 = min(w, cx + rad + 1)
    y1 = min(h, cy + rad + 1)
    for row in range(y0, y1):
        dy = row - cy
        for col in range(x0, x1):
            dx = col - cx
            if dx * dx + dy * dy > r2:
                continue
            y[row * w + col] = yv
            if (row & 1) == 0 and (col & 1) == 0:
                o = (row // 2) * w + col
                uv[o] = u
                uv[o + 1] = v


def paint_pattern(w: int, h: int) -> bytes:
    """Port of nvinfer_e2e paint_pattern plus standing limbs (same YUV)."""
    y = bytearray(bytes([16]) * (w * h))
    uv = bytearray(bytes([128]) * (w * (h // 2)))

    hx = w * 35 // 100
    hy = h * 22 // 100
    hr = w * 8 // 100
    tx = hx - w * 5 // 100
    ty = hy + hr
    tw = w * 10 // 100
    th = h * 28 // 100
    bx = w * 72 // 100
    by = h * 58 // 100
    br = w * 11 // 100

    _disk(y, uv, w, h, hx, hy, hr, 180, 108, 154)
    _fill_y(y, w, tx, ty, tx + tw, ty + th, 90)
    _fill_uv(uv, w, tx, ty, tx + tw, ty + th, 160, 90)

    # Arms / legs: clothing YUV of the torso, attached to the same figure.
    aw = max(4, w * 4 // 100)
    ah = max(8, h * 16 // 100)
    _fill_y(y, w, tx - aw, ty + h * 2 // 100, tx, ty + h * 2 // 100 + ah, 90)
    _fill_uv(uv, w, tx - aw, ty + h * 2 // 100, tx, ty + h * 2 // 100 + ah, 160, 90)
    _fill_y(y, w, tx + tw, ty + h * 2 // 100, tx + tw + aw, ty + h * 2 // 100 + ah, 90)
    _fill_uv(uv, w, tx + tw, ty + h * 2 // 100, tx + tw + aw, ty + h * 2 // 100 + ah, 160, 90)
    lw = max(4, tw // 3)
    lh = max(8, h * 22 // 100)
    llx = tx + tw // 5
    rlx = tx + tw // 2
    _fill_y(y, w, llx, ty + th, llx + lw, ty + th + lh, 90)
    _fill_uv(uv, w, llx, ty + th, llx + lw, ty + th + lh, 160, 90)
    _fill_y(y, w, rlx, ty + th, rlx + lw, ty + th + lh, 90)
    _fill_uv(uv, w, rlx, ty + th, rlx + lw, ty + th + lh, 160, 90)

    _disk(y, uv, w, h, bx, by, br, 210, 80, 180)
    return bytes(y) + bytes(uv)


def main() -> int:
    if len(sys.argv) < 2:
        print("usage: gen_person_nv12.py OUT.nv12 [width height frames]", file=sys.stderr)
        return 2
    out = sys.argv[1]
    w = int(sys.argv[2]) if len(sys.argv) > 2 else 1920
    h = int(sys.argv[3]) if len(sys.argv) > 3 else 1080
    n = int(sys.argv[4]) if len(sys.argv) > 4 else 12
    if w < 2 or h < 2 or w % 2 or h % 2 or n < 1:
        print("FAIL: width/height must be even and >=2; frames>=1", file=sys.stderr)
        return 1
    frame = paint_pattern(w, h)
    with open(out, "wb") as f:
        for _ in range(n):
            f.write(frame)
    print(f"gen_person_nv12: {n}x {w}x{h} NV12 -> {out} ({len(frame) * n} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
