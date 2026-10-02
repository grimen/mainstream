#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""PyNvVideoCodec contract tests (issue #211 / PARITY §12).

Derived from public PyNvVideoCodec 2.1 names (SimpleDecoder / PyNvDecoder /
CreateEncoder) and the packet contract — not from this tree's implementation:

  * Decode H.264 annex-B (or MP4 when a demuxer exists) to ≥1 host ndarray
    whose height/width match the generated clip.
  * Pipeline uses factory ``nvv4l2decoder`` (VA on this box), not a rewrite of
    the C decoder and not a vendored NVIDIA wheel.
  * SKIP without a VA H.264 decoder (vah264dec + H.264 VLD on renderD128),
    matching tests/libs/gstelements/v4l2dec/test_nvv4l2dec_va.c.
  * Encoder (CreateEncoder / PyNvEncoder) is optional once decode works.

Clip generation uses nvv4l2h264enc or x264enc — independent of PyNvEncoder.
"""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "src" / "bindings"))

fails = 0
FRAME_W = 256
FRAME_H = 256
NUM_FRAMES = 8


def check(cond, msg):
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1


def skip(msg):
    print(f"SKIP {msg}")
    sys.exit(0)


def _import_gi():
    try:
        import numpy as np  # noqa: F401
    except ImportError:
        skip("no numpy")
    try:
        import gi

        gi.require_version("Gst", "1.0")
        from gi.repository import Gst
    except (ImportError, ValueError, OSError):
        skip("no gi/GStreamer Python bindings")
    return Gst


def va_h264_decoder_available(Gst) -> bool:
    """Same skip rule as nvv4l2dec_va: ranked vah264dec + VLD (if vainfo)."""
    if not os.path.exists("/dev/dri/renderD128"):
        return False
    fac = Gst.ElementFactory.find("vah264dec")
    if fac is None or fac.get_rank() <= 0:
        return False
    try:
        proc = subprocess.run(
            ["vainfo", "--display", "drm", "--device", "/dev/dri/renderD128"],
            capture_output=True,
            text=True,
            timeout=10,
            check=False,
        )
    except (FileNotFoundError, subprocess.TimeoutExpired):
        return True
    text = (proc.stdout or "") + (proc.stderr or "")
    if not text.strip():
        return True
    for line in text.splitlines():
        if "VAProfileH264" in line and "VAEntrypointVLD" in line:
            return True
    return False


def va_h264_encoder_available(Gst) -> bool:
    if not os.path.exists("/dev/dri/renderD128"):
        return False
    if Gst.ElementFactory.find("vah264enc") is None and (
        Gst.ElementFactory.find("vah264lpenc") is None
    ):
        return False
    try:
        proc = subprocess.run(
            ["vainfo", "--display", "drm", "--device", "/dev/dri/renderD128"],
            capture_output=True,
            text=True,
            timeout=10,
            check=False,
        )
    except (FileNotFoundError, subprocess.TimeoutExpired):
        return True
    text = (proc.stdout or "") + (proc.stderr or "")
    if not text.strip():
        return True
    for line in text.splitlines():
        if "VAProfileH264" in line and "VAEntrypointEncSlice" in line:
            return True
    return False


def _run_launch(Gst, desc: str, timeout_s: int = 20) -> None:
    pipe = Gst.parse_launch(desc)
    bus = pipe.get_bus()
    ret = pipe.set_state(Gst.State.PLAYING)
    if ret == Gst.StateChangeReturn.FAILURE:
        pipe.set_state(Gst.State.NULL)
        raise RuntimeError(f"PLAYING failed: {desc}")
    msg = bus.timed_pop_filtered(
        timeout_s * Gst.SECOND, Gst.MessageType.EOS | Gst.MessageType.ERROR
    )
    pipe.set_state(Gst.State.NULL)
    if msg is None:
        raise TimeoutError(desc)
    if msg.type == Gst.MessageType.ERROR:
        err, dbg = msg.parse_error()
        raise RuntimeError(f"{err.message} ({dbg})")


def generate_h264_annexb(Gst, path: Path, width: int, height: int, nframes: int) -> None:
    """Tiny smpte clip. Prefer nvv4l2h264enc; else x264enc (packet generation list)."""
    loc = str(path)
    raw = (
        f"videotestsrc num-buffers={nframes} pattern=smpte ! "
        f"video/x-raw,format=NV12,width={width},height={height},framerate=30/1 ! "
    )
    sink = f"video/x-h264,stream-format=byte-stream,alignment=au ! filesink location={loc}"
    candidates = []
    if Gst.ElementFactory.find("nvv4l2h264enc"):
        candidates.append(
            raw + "nvv4l2h264enc hw-encode=true iframeinterval=4 insert-sps-pps=true ! " + sink
        )
    if Gst.ElementFactory.find("x264enc"):
        candidates.append(
            raw
            + "x264enc tune=zerolatency speed-preset=ultrafast byte-stream=true "
            + "bframes=0 key-int-max=4 ! "
            + sink
        )
    if not candidates:
        raise RuntimeError("no nvv4l2h264enc or x264enc to generate an annex-B clip")
    last = None
    for desc in candidates:
        try:
            _run_launch(Gst, desc)
            if path.is_file() and path.stat().st_size > 32:
                return
            last = RuntimeError(f"empty clip from {desc}")
        except Exception as exc:  # noqa: BLE001 — try the next generator
            last = exc
    raise RuntimeError(f"failed to generate annex-B clip: {last}")


def _frame_matches_size(frame, width: int, height: int) -> bool:
    if frame is None:
        return False
    if getattr(frame, "dtype", None) is not None and frame.dtype != __import__("numpy").uint8:
        return False
    if frame.ndim == 3:
        return frame.shape[0] == height and frame.shape[1] == width and frame.shape[2] in (3, 4)
    if frame.ndim == 2:
        return frame.shape[1] == width and frame.shape[0] >= height
    return False


def test_cpu_arguments():
    """Argument rejects that do not open a GStreamer pipeline or a device."""
    import pynvvideocodec as nvc

    try:
        nvc.CreateEncoder(64)
        check(False, "CreateEncoder without height must raise TypeError")
    except TypeError:
        pass
    try:
        nvc.CreateEncoder(64, 64, "NV12", True, codec="hevc")
        check(False, "HEVC encoder must be rejected")
    except ValueError:
        pass
    try:
        nvc.PyNvEncoder({"s": "64x64", "codec": "av1"})
        check(False, "AV1 encoder must be rejected")
    except ValueError:
        pass
    try:
        nvc.CreateDecoder()
        check(False, "CreateDecoder without a path must raise TypeError")
    except TypeError:
        pass
    try:
        nvc.PyNvDecoder("/no/such/pynvvideocodec-clip.h264")
        check(False, "missing bitstream must raise FileNotFoundError")
    except FileNotFoundError:
        pass


def test_public_names(nvc, nvc_alias):
    for name in (
        "PyNvDecoder",
        "PyNvEncoder",
        "SimpleDecoder",
        "CreateDecoder",
        "CreateEncoder",
    ):
        check(hasattr(nvc, name), f"pynvvideocodec.{name}")
        check(hasattr(nvc_alias, name), f"PyNvVideoCodec.{name}")
    check(nvc.SimpleDecoder is nvc.PyNvDecoder, "SimpleDecoder is PyNvDecoder subset")
    check(callable(nvc.CreateDecoder), "CreateDecoder callable")
    check(callable(nvc.CreateEncoder), "CreateEncoder callable")


def test_decode_annexb(nvc, Gst, clip: Path):
    check(Gst.ElementFactory.find("nvv4l2decoder") is not None, "nvv4l2decoder factory")
    dec = nvc.CreateDecoder(str(clip), gpu_id=0, usedevicememory=False)
    check(dec is not None, "CreateDecoder annex-B")
    width = dec.Width() if hasattr(dec, "Width") else dec.GetWidth()
    height = dec.Height() if hasattr(dec, "Height") else dec.GetHeight()
    check(int(width) == FRAME_W, f"Width() == {FRAME_W} (got {width})")
    check(int(height) == FRAME_H, f"Height() == {FRAME_H} (got {height})")

    frames = []
    if hasattr(dec, "get_batch_frames"):
        frames = list(dec.get_batch_frames(NUM_FRAMES + 2))
    if not frames and hasattr(dec, "DecodeSingleFrame"):
        while True:
            fr = dec.DecodeSingleFrame()
            if fr is None:
                break
            frames.append(fr)
            if len(frames) >= NUM_FRAMES + 2:
                break
    check(len(frames) >= 1, "decode ≥1 frame")
    if frames:
        fr = frames[0]
        check(
            _frame_matches_size(fr, FRAME_W, FRAME_H),
            f"ndarray size HxW={FRAME_H}x{FRAME_W} got {getattr(fr, 'shape', None)}",
        )
        # videotestsrc smpte is not a dummy 0x10 fill from nvv4l2decoder's dummy NV12.
        std = float(fr.std())
        check(std > 5.0, f"decoded frame has content (std={std:.3f}, not dummy fill)")
        check(int(fr.min()) != int(fr.max()), "decoded frame is not a flat fill")
    if hasattr(dec, "close"):
        dec.close()

    # Same surface under the VPF/2.x file constructor name.
    dec2 = nvc.PyNvDecoder(str(clip))
    one = dec2.DecodeSingleFrame() if hasattr(dec2, "DecodeSingleFrame") else None
    if one is None and hasattr(dec2, "get_batch_frames"):
        got = dec2.get_batch_frames(1)
        one = got[0] if got else None
    check(one is not None, "PyNvDecoder.DecodeSingleFrame")
    check(_frame_matches_size(one, FRAME_W, FRAME_H), "PyNvDecoder frame size")
    if hasattr(dec2, "close"):
        dec2.close()


def test_encode_optional(nvc, Gst, frames):
    if not frames:
        print("encode: no decoded frames to re-encode")
        return
    if Gst.ElementFactory.find("nvv4l2h264enc") is None:
        print("encode: nvv4l2h264enc factory missing — optional, decode is the gate")
        return
    if not va_h264_encoder_available(Gst):
        print("encode: no VA H.264 EncSlice — optional, decode is the gate")
        return
    try:
        fr = frames[0]
        h, w = int(fr.shape[0]), int(fr.shape[1])
        fmt = "RGB"
        if fr.ndim == 3 and fr.shape[2] == 4:
            fmt = "RGBA"
        elif fr.ndim == 2:
            fmt = "NV12"
            h = FRAME_H
            w = FRAME_W
        enc = nvc.CreateEncoder(w, h, fmt, True, codec="h264", fps=30, gop=4)
        bits = b""
        for frame in frames[:4]:
            out = enc.Encode(frame)
            if out:
                bits += bytes(out)
        tail = enc.EndEncode() if hasattr(enc, "EndEncode") else b""
        if tail:
            bits += bytes(tail)
        if hasattr(enc, "close"):
            enc.close()
    except Exception as exc:
        print(f"encode optional failed ({exc}) — decode is the gate")
        return
    check(len(bits) > 16, "CreateEncoder produced H.264 bytes")
    annex = bits[:8]
    check(
        annex.startswith(b"\x00\x00\x00\x01")
        or annex.startswith(b"\x00\x00\x01")
        or b"\x00\x00\x01" in bits[:16],
        "encoder bitstream is annex-B",
    )


def main():
    Gst = _import_gi()
    import numpy as np

    test_cpu_arguments()
    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1

    plugin = REPO / "build" / "gst-plugins"
    if plugin.is_dir():
        cur = os.environ.get("GST_PLUGIN_PATH", "")
        os.environ["GST_PLUGIN_PATH"] = str(plugin) + ((os.pathsep + cur) if cur else "")

    import PyNvVideoCodec as nvc_alias
    import pynvvideocodec as nvc
    from pynvvideocodec._gst import ensure_gst

    Gst.init(None)
    ensure_gst()
    if not va_h264_decoder_available(Gst):
        skip("no VA decode (vah264dec / H.264 VLD on /dev/dri/renderD128)")

    test_public_names(nvc, nvc_alias)

    with tempfile.TemporaryDirectory(prefix="pynvvc-") as td:
        clip = Path(td) / "clip.h264"
        try:
            generate_h264_annexb(Gst, clip, FRAME_W, FRAME_H, NUM_FRAMES)
        except Exception as exc:
            check(False, f"generate annex-B clip: {exc}")
            if fails:
                print(f"\n{fails} FAILURES", file=sys.stderr)
                return 1
            return 0
        check(clip.is_file() and clip.stat().st_size > 32, "generated annex-B is non-empty")
        test_decode_annexb(nvc, Gst, clip)

        # Optional encode uses decoded frames when the decoder still has them —
        # re-decode a few for the encoder input.
        dec = nvc.PyNvDecoder(str(clip))
        frames = []
        if hasattr(dec, "get_batch_frames"):
            frames = list(dec.get_batch_frames(4))
        else:
            for _ in range(4):
                fr = dec.DecodeSingleFrame()
                if fr is None:
                    break
                frames.append(fr)
        if hasattr(dec, "close"):
            dec.close()
        test_encode_optional(nvc, Gst, frames)
        _ = np  # numpy used via frame.std in decode test

    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1
    print("pynvvideocodec contract conformance passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
