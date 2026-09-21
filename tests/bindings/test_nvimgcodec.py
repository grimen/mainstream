# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""nvimgcodec Python contract — public nvImageCodec surface, not the C impl.

Docs: https://docs.nvidia.com/cuda/nvimagecodec/
  from nvidia import nvimgcodec
  img = nvimgcodec.Decoder().read(path)  # width/height
  nvimgcodec.Encoder().write(out, img)

JPEG via turbojpeg / VA vajpegdec. Do not load CUDA nvJPEG extras.
SKIP live decode if no turbojpeg and no vajpegdec.
"""

import pathlib
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))

import nvimgcodec as nic
from nvidia import nvimgcodec as nvidia_nic

fails = 0
FIXTURE = pathlib.Path(__file__).resolve().parents[1] / "libs/nvimgcodec/rgb_32x24.jpg"


def check(cond, msg):
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1


def test_imports_and_census():
    check(nic.Decoder is nvidia_nic.Decoder, "from nvidia import nvimgcodec aliases Decoder")
    check(callable(nic.Decoder), "Decoder")
    check(callable(nic.Encoder), "Encoder")
    check(hasattr(nic, "Image"), "Image")
    check("nvjpeg" not in (nic.backend() or "").lower(), "backend is not CUDA nvJPEG")
    cs = nic.CodeStream(FIXTURE)
    check(cs.width == 32 and cs.height == 24, "CodeStream SOF 32x24")


def test_read_decode_size():
    dec = nic.Decoder()
    img = dec.read(str(FIXTURE))
    check(img is not None, "Decoder.read")
    check(img.width == 32, "read width")
    check(img.height == 24, "read height")
    check(tuple(img.shape)[:2] == (24, 32), "shape is HWC (24, 32, C)")
    check(int(img.num_channels) == 3, "RGB channels")
    host = img.cpu()
    check(host.width == 32 and host.height == 24, "cpu() keeps size")
    iface = host.__array_interface__
    check(iface["shape"][0] == 24 and iface["shape"][1] == 32, "array_interface H,W")
    check(iface["typestr"] in ("|u1", "u1", "<u1"), "uint8")
    check(iface["data"][0], "host pointer")

    data = FIXTURE.read_bytes()
    img2 = dec.decode(data)
    check(img2.width == 32 and img2.height == 24, "Decoder.decode(bytes)")
    batch = dec.read([str(FIXTURE)])
    check(len(batch) == 1 and batch[0].width == 32, "Decoder.read(list)")


def test_encode_roundtrip():
    dec = nic.Decoder()
    img = dec.read(str(FIXTURE))
    enc = nic.Encoder()
    try:
        blob = enc.encode(img, "jpeg")
    except nic.NvImageCodecException:
        print("note: encode roundtrip unavailable (no turbojpeg/vajpegenc/jpegenc)")
        return
    check(isinstance(blob, (bytes, bytearray)) and blob[:2] == b"\xff\xd8", "encode jpeg SOI")
    back = dec.decode(blob)
    check(back.width == img.width and back.height == img.height, "encode→decode size")
    with tempfile.TemporaryDirectory() as td:
        out = pathlib.Path(td) / "out.jpg"
        written = enc.write(str(out), img)
        check(pathlib.Path(written).is_file() and out.stat().st_size > 4, "Encoder.write")
        reread = nvidia_nic.Decoder().read(str(out))
        check(reread.width == 32 and reread.height == 24, "write/read nvidia shim")


def test_bad_input():
    dec = nic.Decoder()
    raised = False
    try:
        dec.decode(b"not-a-jpeg")
    except nic.NvImageCodecException:
        raised = True
    check(raised, "decode garbage raises")


def main():
    if not FIXTURE.is_file():
        print("FAIL: missing fixture", FIXTURE, file=sys.stderr)
        return 1
    test_imports_and_census()
    if not nic.available() or not (nic.has_turbojpeg() or nic.has_vajpegdec()):
        print("SKIP no turbojpeg and no vajpegdec")
        return 1 if fails else 0
    test_read_decode_size()
    test_encode_roundtrip()
    test_bad_input()
    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1
    print(f"nvimgcodec python census passed (backend={nic.backend()})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
