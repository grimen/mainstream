# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""cvcuda Python contract — public CV-CUDA / DeepStream Libraries surface.

Docs:
  https://docs.nvidia.com/metropolis/deepstream/dev-guide/text/DS_Libraries.html
  https://cvcuda.github.io/CV-CUDA/modules/python/operators.html

  import cvcuda
  t = cvcuda.as_tensor(image, "HWC")
  cvcuda.resize(t, (16, 12, 3), cvcuda.Interp.LINEAR)
  cvcuda.cvtcolor(t, cvcuda.ColorConversion.RGB2GRAY)
  cvcuda.normalize(t, base, scale)
  cvcuda.customcrop(t, cvcuda.RectI(x, y, w, h))

CPU always. HIP is the C cvcuda_gpu test (SKIP without device).
"""

from __future__ import annotations

import pathlib
import struct
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))

import cvcuda
import nvcv

fails = 0


def check(cond, msg):
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1


def _rgb(h, w, r, g, b):
    row = bytes((r, g, b)) * w
    return cvcuda.as_tensor(row * h, "HWC", shape=(h, w, 3))


def test_imports_and_census():
    check(cvcuda.resize is not None, "resize")
    check(callable(cvcuda.cvtcolor), "cvtcolor")
    check(callable(cvcuda.cvtColor), "cvtColor alias")
    check(callable(cvcuda.normalize), "normalize")
    check(callable(cvcuda.customcrop), "customcrop")
    check(callable(cvcuda.flip), "flip")
    check(callable(cvcuda.rotate90), "rotate90")
    check(callable(cvcuda.threshold), "threshold")
    check(callable(cvcuda.erode), "erode")
    check(callable(cvcuda.dilate), "dilate")
    check(callable(cvcuda.pad), "pad")
    check(callable(cvcuda.crop), "crop alias")
    check(cvcuda.Interp.LINEAR == 1, "Interp.LINEAR")
    check(cvcuda.Interp.CUBIC == 2, "Interp.CUBIC")
    check(cvcuda.Interp.NEAREST == 0, "Interp.NEAREST")
    check(int(cvcuda.ColorConversion.RGB2GRAY) == 7, "RGB2GRAY")
    check(cvcuda.NormalizeFlags.SCALE_IS_STDDEV == 1, "SCALE_IS_STDDEV")
    check(nvcv.Tensor is cvcuda.Tensor, "from nvcv import Tensor")
    check(cvcuda.backend() in ("cpu", "hip"), "backend cpu|hip")
    check("cuda" not in (cvcuda.backend() or ""), "backend is not CUDA")


def test_resize_32x24_to_16x12():
    src = _rgb(24, 32, 180, 20, 40)
    out = cvcuda.resize(src, (12, 16, 3), cvcuda.Interp.LINEAR)
    check(out.height == 12 and out.width == 16 and out.channels == 3, "resize 16x12x3")
    check(out.height == 12 and out.width == 16 and out.channels == 3, "resize HWC props")
    host = out.cpu()
    iface = host.__array_interface__
    check(iface["shape"][0] == 12 and iface["shape"][1] == 16, "array_interface H,W")
    pix = bytes(host)[:3]
    check(pix[0] == 180 and pix[2] == 40, "solid linear keeps color")

    split = bytearray(24 * 32 * 3)
    for y in range(24):
        for x in range(32):
            i = (y * 32 + x) * 3
            if x < 16:
                split[i] = 255
            else:
                split[i + 2] = 255
    t = cvcuda.as_tensor(bytes(split), "HWC", shape=(24, 32, 3))
    n = cvcuda.resize(t, (12, 16, 3), cvcuda.Interp.NEAREST).cpu()
    raw = bytes(n)
    check(raw[0] == 255 and raw[1] == 0 and raw[2] == 0, "nearest left red")
    mid = (0 * 16 + 8) * 3
    check(raw[mid] == 0 and raw[mid + 2] == 255, "nearest right blue")


def test_cvtcolor_rgb_gray():
    src = _rgb(24, 32, 255, 0, 0)
    g = cvcuda.cvtcolor(src, cvcuda.ColorConversion.RGB2GRAY)
    check(g.height == 24 and g.width == 32 and g.channels == 1, "gray shape")
    y = bytes(g.cpu())[0]
    check(75 <= y <= 77, "red luma ~76")
    g2 = cvcuda.cvtColor(src, cvcuda.ColorConversion.RGB2GRAY)
    check(bytes(g2.cpu())[0] == y, "cvtColor alias")


def test_normalize():
    raw = bytearray(8 * 8 * 3 * 4)
    for i in range(8 * 8 * 3):
        raw[i * 4 : i * 4 + 4] = struct.pack("<f", 10.0)
    t = cvcuda.as_tensor(bytes(raw), "HWC", shape=(8, 8, 3), dtype=cvcuda.Type.F32)
    out = cvcuda.normalize(t, [2.0, 2.0, 2.0], [0.5, 0.5, 0.5])
    host = out.cpu()
    val = struct.unpack_from("<f", bytes(host), 0)[0]
    check(abs(val - 4.0) < 1e-4, "normalize (10-2)*0.5")
    check(host.height == 8 and host.channels == 3, "normalize shape")


def test_crop():
    raw = bytearray(24 * 32 * 3)
    for y in range(24):
        for x in range(32):
            i = (y * 32 + x) * 3
            raw[i] = (y * 32 + x) & 255
            raw[i + 1] = y
            raw[i + 2] = x
    t = cvcuda.as_tensor(bytes(raw), "HWC", shape=(24, 32, 3))
    rect = cvcuda.RectI(4, 3, 10, 8)
    c = cvcuda.customcrop(t, rect)
    check(c.width == 10 and c.height == 8 and c.channels == 3, "crop 10x8x3")
    pix = bytes(c.cpu())[:3]
    check(pix[1] == 3 and pix[2] == 4, "crop origin")
    c2 = cvcuda.crop(t, rect)
    check(c2.width == 10 and bytes(c2.cpu())[:3] == pix, "crop alias")


def _ramp():
    h, w, c = 3, 4, 3
    raw = bytearray(h * w * c)
    for y in range(h):
        for x in range(w):
            i = (y * w + x) * c
            raw[i] = y * 10 + x + 1
            raw[i + 1] = 100 + y * 3 + x
            raw[i + 2] = 200 + y + x * 5
    return cvcuda.as_tensor(bytes(raw), "HWC", shape=(h, w, c))


def _at(raw, w, c, y, x, ch):
    return raw[((y * w) + x) * c + ch]


def test_more_operators():
    prev = cvcuda.backend()
    cvcuda.set_backend("cpu")
    try:
        src = _ramp()
        horiz = bytes(cvcuda.flip(src, 1).cpu())
        check(_at(horiz, 4, 3, 0, 0, 0) == 4, "py flip-h corner")
        check(_at(horiz, 4, 3, 0, 3, 0) == 1, "py flip-h unique moved")
        check(_at(horiz, 4, 3, 0, 0, 1) == 103, "py flip-h ch1")
        vert = bytes(cvcuda.flip(src, 0).cpu())
        check(_at(vert, 4, 3, 0, 0, 0) == 21, "py flip-v")
        rot = cvcuda.rotate90(src, 1)
        check(rot.height == 4 and rot.width == 3, "py rot1 shape")
        rb = bytes(rot.cpu())
        check(_at(rb, 3, 3, 0, 0, 0) == 4, "py rot1 corner")
        check(_at(rb, 3, 3, 3, 0, 0) == 1, "py rot1 unique")
        check(bytes(cvcuda.rotate90(src, 2).cpu())[0] == 24, "py rot2")
        thr = bytes(cvcuda.threshold(src, 12, 200).cpu())
        check(_at(thr, 4, 3, 1, 1, 0) == 0, "py thresh equal")
        check(_at(thr, 4, 3, 1, 2, 0) == 200, "py thresh greater")
        er = bytes(cvcuda.erode(src).cpu())
        check(_at(er, 4, 3, 1, 1, 0) == 1, "py erode ch0")
        check(_at(er, 4, 3, 1, 1, 2) == 200, "py erode ch2")
        di = bytes(cvcuda.dilate(src).cpu())
        check(_at(di, 4, 3, 1, 1, 0) == 23, "py dilate ch0")
        check(_at(di, 4, 3, 1, 1, 2) == 212, "py dilate ch2")
        padded = cvcuda.pad(src, 1, 2, 1, 0, 7)
        check(padded.height == 6 and padded.width == 5, "py pad shape")
        pb = bytes(padded.cpu())
        check(_at(pb, 5, 3, 0, 0, 0) == 7, "py pad border")
        check(_at(pb, 5, 3, 1, 1, 0) == 1, "py pad interior")
        try:
            cvcuda.rotate90(src, 0)
            check(False, "py bad k")
        except cvcuda.CvcudaError:
            check(True, "py bad k")
        try:
            cvcuda.pad(src, -1, 0, 0, 0, 0)
            check(False, "py pad negative")
        except cvcuda.CvcudaError:
            check(True, "py pad negative")
    finally:
        cvcuda.set_backend(prev)


def test_stream_and_as_tensor():
    s = cvcuda.Stream()
    with s:
        t = _rgb(4, 4, 1, 2, 3)
        r = cvcuda.resize(t, (2, 2, 3), cvcuda.Interp.NEAREST, stream=s)
    check(r.width == 2 and r.height == 2, "stream resize")
    check(hasattr(s, "handle"), "Stream.handle")


def main():
    test_imports_and_census()
    test_resize_32x24_to_16x12()
    test_cvtcolor_rgb_gray()
    test_normalize()
    test_crop()
    test_more_operators()
    test_stream_and_as_tensor()
    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1
    print(f"cvcuda python census passed (backend={cvcuda.backend()})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
