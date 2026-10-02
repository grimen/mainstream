#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""AMD VA/VCN round-trip for the shipped PyNvVideoCodec subset (#390).

The pattern is built in memory (four solid quadrants, each with a short
vertical ramp). It is encoded with CreateEncoder / nvv4l2h264enc and decoded
with PyNvDecoder / nvv4l2decoder. A software encoder (x264enc, avenc_h264,
openh264enc) cannot pass: the live bin must contain a VA H.264 encoder and
decoder on the selected DRM node.

Lossy tolerance: luma mean absolute error against the source pattern is
below 25.0 (8-bit). Quadrant mean brightness stays strictly increasing.

SKIP only when MAINSTREAM_REQUIRE_VA is unset and the nvv4l2 or matching
VA H.264 factory is missing. MAINSTREAM_REQUIRE_VA=1 fails instead.
"""

from __future__ import annotations

import os
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "src" / "bindings"))

# RX 7900 XT on this host. Prefer its render node whenever the nvv4l2
# elements select a DRM device (MAINSTREAM_DRM_DEVICE / VA render node).
RX7900_PCI = "0000:03:00.0"
FRAME_W = 256
FRAME_H = 256
NUM_FRAMES = 4
# Stated lossy tolerance for H.264 on this flat quadrant ramp (8-bit MAE).
MAE_TOLERANCE = 25.0
QUADRANT_BASES = (24, 88, 152, 216)

SW_ENCODERS = {"x264enc", "x265enc", "avenc_h264", "avenc_h265", "openh264enc"}
SW_DECODERS = {"avdec_h264", "avdec_h265", "openh264dec", "avdec_h264_sw"}
VA_ENC_RE = re.compile(r"^va(?:renderD\d+)?h264(?:lp)?enc$")
VA_DEC_RE = re.compile(r"^va(?:renderD\d+)?h264dec$")

fails = 0


def check(cond, msg) -> None:
    global fails
    if not cond:
        print(f"FAIL: {msg}", file=sys.stderr)
        fails += 1


def require_va() -> bool:
    return os.environ.get("MAINSTREAM_REQUIRE_VA") == "1"


def unavailable(msg: str) -> None:
    if require_va():
        print(f"FAIL: {msg}", file=sys.stderr)
        raise SystemExit(1)
    print(f"SKIP {msg}")
    raise SystemExit(0)


def render_node_for_pci(pci: str) -> str | None:
    root = Path("/sys/class/drm")
    if not root.is_dir():
        return None
    for node in sorted(p for p in root.glob("renderD*") if p.is_dir() or p.is_symlink()):
        uevent = node / "device" / "uevent"
        try:
            text = uevent.read_text()
        except OSError:
            continue
        if f"PCI_SLOT_NAME={pci}" not in text:
            continue
        path = f"/dev/dri/{node.name}"
        if os.path.exists(path):
            return path
    return None


def select_render_node() -> str:
    """Pin encode/decode at the 7900 XT node when that PCI device is present."""
    preferred = render_node_for_pci(RX7900_PCI)
    if preferred:
        os.environ["MAINSTREAM_DRM_DEVICE"] = preferred
        number = preferred.rsplit("renderD", 1)[-1]
        os.environ["MAINSTREAM_VA_RENDER_DEVICE"] = number
        return preferred
    fallback = os.environ.get("MAINSTREAM_DRM_DEVICE") or "/dev/dri/renderD128"
    if not os.path.exists(fallback):
        unavailable(f"no DRM render node for {RX7900_PCI} ({fallback} missing)")
    os.environ["MAINSTREAM_DRM_DEVICE"] = fallback
    number = fallback.rsplit("renderD", 1)[-1]
    if number.isdigit():
        os.environ["MAINSTREAM_VA_RENDER_DEVICE"] = number
    return fallback


def quadrant_luma(width: int, height: int):
    import numpy as np

    luma = np.empty((height, width), dtype=np.uint8)
    h2, w2 = height // 2, width // 2
    spans = (
        (0, h2, 0, w2),
        (0, h2, w2, width),
        (h2, height, 0, w2),
        (h2, height, w2, width),
    )
    for base, (y0, y1, x0, x1) in zip(QUADRANT_BASES, spans, strict=True):
        rows = np.arange(y1 - y0, dtype=np.float32)
        ramp = (rows * (16.0 / max(y1 - y0 - 1, 1)))[:, None]
        luma[y0:y1, x0:x1] = np.clip(base + ramp, 0, 255).astype(np.uint8)
    return luma


def nv12_frame(luma):
    import numpy as np

    height, width = luma.shape
    uv = np.full((height // 2, width), 128, dtype=np.uint8)
    return np.concatenate([luma.reshape(-1), uv.reshape(-1)])


def walk_bin(element):
    """(name, factory, device-path) for element and its descendants."""
    from gi.repository import Gst

    rows = []

    def add(el):
        factory = el.get_factory()
        name = factory.get_name() if factory is not None else ""
        path = ""
        if el.find_property("device-path") is not None:
            path = el.get_property("device-path") or ""
        rows.append((el.get_name(), name, path))

    add(element)
    if not isinstance(element, Gst.Bin):
        return rows
    iterator = element.iterate_recurse()
    while True:
        result, child = iterator.next()
        if result == Gst.IteratorResult.OK:
            add(child)
        elif result == Gst.IteratorResult.RESYNC:
            iterator.resync()
        else:
            break
    return rows


def va_factory_on_node(Gst, node: str, suffixes: tuple[str, ...]) -> str | None:
    registry = Gst.Registry.get()
    for feat in registry.get_feature_list(Gst.ElementFactory):
        name = feat.get_name()
        if not name.startswith("va") or name.startswith("vaapi"):
            continue
        if not any(name.endswith(suffix) for suffix in suffixes):
            continue
        element = Gst.ElementFactory.make(name, None)
        if element is None or element.find_property("device-path") is None:
            continue
        if element.get_property("device-path") == node:
            return name
    return None


def assert_hw_codec(rows, outer_name: str, inner_re, node: str, banned: set[str], role: str):
    factories = [factory for _name, factory, _path in rows if factory]
    check(outer_name in factories, f"{role} outer factory {outer_name} (got {factories})")
    banned_hit = sorted(set(factories) & banned)
    check(not banned_hit, f"{role} used software codec {banned_hit}")
    va_rows = [(factory, path) for _name, factory, path in rows if inner_re.match(factory or "")]
    check(va_rows, f"{role} inner VA factory missing in {factories}")
    if va_rows:
        check(
            any(path == node for _factory, path in va_rows),
            f"{role} VA device-path {node} (got {va_rows})",
        )
    return va_rows[0][0] if va_rows else ""


def decoded_luma(frame, width: int, height: int):
    if getattr(frame, "ndim", None) == 2 and frame.shape[1] == width and frame.shape[0] >= height:
        return frame[:height, :width]
    return None


def quadrant_means(luma) -> list[float]:
    height, width = luma.shape
    h2, w2 = height // 2, width // 2
    return [
        float(luma[:h2, :w2].mean()),
        float(luma[:h2, w2:].mean()),
        float(luma[h2:, :w2].mean()),
        float(luma[h2:, w2:].mean()),
    ]


def main() -> int:
    global fails
    node = select_render_node()
    plugin = REPO / "build" / "gst-plugins"
    if plugin.is_dir():
        current = os.environ.get("GST_PLUGIN_PATH", "")
        os.environ["GST_PLUGIN_PATH"] = str(plugin) + (os.pathsep + current if current else "")

    try:
        import numpy as np
    except ImportError:
        unavailable("no numpy")
    try:
        import gi

        gi.require_version("Gst", "1.0")
    except (ImportError, ValueError):
        unavailable("no gi/GStreamer Python bindings")

    import pynvvideocodec as nvc
    from pynvvideocodec._gst import ensure_gst, have_factory

    Gst = ensure_gst()
    if not have_factory("nvv4l2h264enc") or not have_factory("nvv4l2decoder"):
        unavailable("nvv4l2h264enc or nvv4l2decoder factory missing (GST_PLUGIN_PATH)")
    enc_factory = va_factory_on_node(Gst, node, ("h264enc", "h264lpenc"))
    dec_factory = va_factory_on_node(Gst, node, ("h264dec",))
    if enc_factory is None or dec_factory is None:
        unavailable(f"VA H.264 encoder/decoder factory missing on {node}")

    luma = quadrant_luma(FRAME_W, FRAME_H)
    frame = nv12_frame(luma)
    enc = nvc.CreateEncoder(
        FRAME_W,
        FRAME_H,
        "NV12",
        True,
        codec="h264",
        fps=30,
        gop=1,
        bitrate=10_000_000,
    )
    enc._pipeline.get_state(5 * Gst.SECOND)
    enc_rows = walk_bin(enc._pipeline.get_by_name("enc"))
    inner_enc = assert_hw_codec(enc_rows, "nvv4l2h264enc", VA_ENC_RE, node, SW_ENCODERS, "encode")

    bits = bytearray()
    try:
        for _ in range(NUM_FRAMES):
            bits.extend(enc.Encode(frame))
        bits.extend(enc.EndEncode())
    finally:
        enc.close()
        enc.close()

    check(len(bits) > 0, "encoder produced a non-empty bitstream")
    check(
        bytes(bits).startswith(b"\x00\x00\x00\x01") or bytes(bits).startswith(b"\x00\x00\x01"),
        "bitstream is Annex-B",
    )
    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1

    clip = Path(os.environ.get("TMPDIR", "/tmp")) / f"pynvvideocodec-va-390-{os.getpid()}.h264"
    clip.write_bytes(bytes(bits))
    frames = []
    inner_dec = ""
    try:
        dec = nvc.PyNvDecoder(str(clip), output_color_type="native")
        dec_rows = walk_bin(dec._pipeline.get_by_name("nvdec"))
        inner_dec = assert_hw_codec(
            dec_rows, "nvv4l2decoder", VA_DEC_RE, node, SW_DECODERS, "decode"
        )
        check(dec.Width() == FRAME_W, f"Width() == {FRAME_W} (got {dec.Width()})")
        check(dec.Height() == FRAME_H, f"Height() == {FRAME_H} (got {dec.Height()})")
        frames = []
        while len(frames) < NUM_FRAMES + 2:
            got = dec.DecodeSingleFrame()
            if got is None:
                break
            frames.append(got)
        dec.close()
        dec.close()
    finally:
        clip.unlink(missing_ok=True)

    check(len(frames) > 0, "decoded frame count > 0")
    worst_mae = None
    for index, got in enumerate(frames):
        plane = decoded_luma(got, FRAME_W, FRAME_H)
        check(plane is not None, f"frame {index} luma shape {getattr(got, 'shape', None)}")
        if plane is None:
            continue
        check(int(plane.max()) > 0 and not np.all(plane == 0), f"frame {index} is non-empty")
        mae = float(np.mean(np.abs(plane.astype(np.int16) - luma.astype(np.int16))))
        worst_mae = mae if worst_mae is None else max(worst_mae, mae)
        check(mae < MAE_TOLERANCE, f"frame {index} luma MAE {mae:.3f} < {MAE_TOLERANCE}")
        means = quadrant_means(plane)
        ordered = all(means[i] + 20.0 <= means[i + 1] for i in range(3))
        check(ordered, f"frame {index} quadrant brightness order {means}")

    if fails:
        print(f"\n{fails} FAILURES", file=sys.stderr)
        return 1

    # The printed factory is the nvv4l2 element that actually encoded.
    # inner_enc / inner_dec are the VA elements inside that bin (not x264).
    print(f"PYNV_VA_OK bytes={len(bits)} frames={len(frames)} factory=nvv4l2h264enc")
    print(
        f"inner enc={inner_enc} dec={inner_dec} device={node} "
        f"mae={0.0 if worst_mae is None else worst_mae:.3f}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
