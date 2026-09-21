# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""H.264 encode via nvv4l2h264enc (VA / VCN). Optional once decode works."""

from __future__ import annotations

import numpy as np

from . import _gst


def _parse_bitrate(value, default: int = 4_000_000) -> int:
    if value is None:
        return default
    if isinstance(value, (int, float)):
        return int(value)
    text = str(value).strip().lower()
    try:
        if text.endswith("m"):
            return int(float(text[:-1]) * 1_000_000)
        if text.endswith("k"):
            return int(float(text[:-1]) * 1_000)
        return int(float(text))
    except ValueError:
        return default


def _frame_bytes(frame: np.ndarray, fmt: str, width: int, height: int) -> bytes:
    arr = np.ascontiguousarray(frame)
    fmt_u = fmt.upper()
    if fmt_u in ("RGB", "BGR"):
        if arr.ndim != 3 or arr.shape[0] != height or arr.shape[1] != width or arr.shape[2] != 3:
            raise ValueError(f"expected {height}x{width}x3 {fmt}, got {arr.shape}")
        return arr.astype(np.uint8, copy=False).tobytes()
    if fmt_u in ("RGBA", "BGRA", "RGBX", "BGRX"):
        if arr.ndim != 3 or arr.shape[0] != height or arr.shape[1] != width or arr.shape[2] != 4:
            raise ValueError(f"expected {height}x{width}x4 {fmt}, got {arr.shape}")
        return arr.astype(np.uint8, copy=False).tobytes()
    # NV12
    need = width * height * 3 // 2
    flat = arr.astype(np.uint8, copy=False).reshape(-1)
    if flat.size < need:
        raise ValueError(f"expected NV12 {width}x{height} ({need} bytes), got {flat.size}")
    return flat[:need].tobytes()


class PyNvEncoder:
    """Encode host ndarrays to H.264 annex-B through nvv4l2h264enc.

    ``CreateEncoder(width, height, fmt, usecpuinputbuffer, **kwargs)`` plus
    VPF-style ``PyNvEncoder({"s": "256x256", "codec": "h264"})``.
    """

    def __init__(self, width, height=None, fmt="NV12", usecpuinputbuffer=True, **kwargs):
        del usecpuinputbuffer
        if isinstance(width, dict):
            cfg = dict(width)
            size = str(cfg.get("s") or cfg.get("size") or "0x0")
            w_s, h_s = size.lower().split("x")
            width, height = int(w_s), int(h_s)
            fmt = cfg.get("fmt") or cfg.get("format") or fmt
            kwargs = {**cfg, **kwargs}
        if height is None:
            raise TypeError("PyNvEncoder requires width and height")
        self._width = int(width)
        self._height = int(height)
        self._fmt = str(fmt)
        codec = str(kwargs.get("codec", "h264")).lower()
        if codec not in ("h264", "avc"):
            raise ValueError("v1 encoder subset is H.264 only")
        fps = int(kwargs.get("fps", 30) or 30)
        gop = int(kwargs.get("gop") or kwargs.get("iframeinterval") or 30)
        bitrate = _parse_bitrate(kwargs.get("bitrate"))
        Gst = _gst.ensure_gst()
        if not _gst.have_factory("nvv4l2h264enc"):
            raise RuntimeError(
                "nvv4l2h264enc factory missing (build gstnvv4l2enc and set GST_PLUGIN_PATH)"
            )
        loc_fmt = self._fmt
        if loc_fmt.upper() in ("RGBX", "BGRX"):
            loc_fmt = "RGBx" if loc_fmt.upper().startswith("RGB") else "BGRx"
        raw = (
            f"appsrc name=src is-live=false format=time block=true "
            f"caps=video/x-raw,format={loc_fmt},width={self._width},height={self._height},"
            f"framerate={fps}/1 ! "
        )
        if loc_fmt.upper() not in ("NV12",):
            cvt = "videoconvert ! video/x-raw,format=NV12 ! "
        else:
            cvt = ""
        enc = (
            f"nvv4l2h264enc name=enc hw-encode=true iframeinterval={gop} "
            f"insert-sps-pps=true bitrate={bitrate} ! "
        )
        sink = "appsink name=sink sync=false max-buffers=16 drop=false emit-signals=false"
        self._pipeline = Gst.parse_launch(raw + cvt + enc + sink)
        self._src = self._pipeline.get_by_name("src")
        self._sink = self._pipeline.get_by_name("sink")
        self._pts = 0
        self._duration = int(Gst.SECOND // max(fps, 1))
        self._closed = False
        _gst.set_playing(self._pipeline)

    def _pull_available(self, timeout_ns: int = 0) -> bytes:
        bits = bytearray()
        while True:
            sample = self._sink.emit("try-pull-sample", timeout_ns)
            if sample is None:
                break
            buf = sample.get_buffer()
            Gst = _gst.ensure_gst()
            ok, mapped = buf.map(Gst.MapFlags.READ)
            if ok:
                try:
                    bits.extend(bytes(mapped.data))
                finally:
                    buf.unmap(mapped)
            timeout_ns = 0
        return bytes(bits)

    def Encode(self, frame, pic_flags=None, sei_messages=None) -> bytes:
        del pic_flags, sei_messages
        if self._closed:
            raise RuntimeError("encoder closed")
        Gst = _gst.ensure_gst()
        payload = _frame_bytes(np.asarray(frame), self._fmt, self._width, self._height)
        buf = Gst.Buffer.new_allocate(None, len(payload), None)
        buf.fill(0, payload)
        buf.pts = self._pts
        buf.dts = self._pts
        buf.duration = self._duration
        self._pts += self._duration
        ret = self._src.emit("push-buffer", buf)
        if ret != Gst.FlowReturn.OK:
            raise RuntimeError(f"appsrc push-buffer: {ret}")
        # Encoder may buffer; a short wait collects latency-0 AUs when present.
        return self._pull_available(timeout_ns=int(0.15 * Gst.SECOND))

    def EncodeSingleFrame(self, frame) -> bytes:
        return self.Encode(frame)

    def EndEncode(self) -> bytes:
        if self._closed:
            return b""
        Gst = _gst.ensure_gst()
        self._src.emit("end-of-stream")
        bits = bytearray(self._pull_available(timeout_ns=int(0.2 * Gst.SECOND)))
        kind, info = _gst.wait_eos_or_error(self._pipeline, timeout_s=10)
        bits.extend(self._pull_available(timeout_ns=0))
        self.close()
        if kind == "error":
            raise RuntimeError(info)
        return bytes(bits)

    def close(self):
        if self._closed:
            return
        self._closed = True
        if getattr(self, "_pipeline", None) is not None:
            _gst.set_null(self._pipeline)
            self._pipeline = None

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        if not self._closed:
            try:
                self.EndEncode()
            except Exception:
                self.close()
        return False

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass


def CreateEncoder(width, height, fmt="NV12", usecpuinputbuffer=True, **kwargs):
    return PyNvEncoder(width, height, fmt, usecpuinputbuffer, **kwargs)
