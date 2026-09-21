# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""File-based H.264 decode via nvv4l2decoder (VA / VCN).

PyNvVideoCodec 2.x names used here: SimpleDecoder / PyNvDecoder / CreateDecoder.
v1 returns host uint8 ndarrays (RGB or NV12). CUDA device frames are out of v1.
"""

from __future__ import annotations

import time
from pathlib import Path

import numpy as np

from . import _gst


def _is_annexb(path: Path) -> bool:
    with path.open("rb") as fh:
        head = fh.read(5)
    return head.startswith(b"\x00\x00\x00\x01") or head.startswith(b"\x00\x00\x01")


def _sample_to_ndarray(sample) -> np.ndarray:
    Gst = _gst.ensure_gst()
    buf = sample.get_buffer()
    caps = sample.get_caps()
    if buf is None or caps is None or caps.get_size() == 0:
        raise RuntimeError("decoded sample missing buffer/caps")
    struct = caps.get_structure(0)
    ok_w, width = struct.get_int("width")
    ok_h, height = struct.get_int("height")
    fmt = struct.get_string("format") or "RGB"
    if not ok_w or not ok_h or width <= 0 or height <= 0:
        raise RuntimeError("decoded caps missing width/height")
    ok, mapped = buf.map(Gst.MapFlags.READ)
    if not ok:
        raise RuntimeError("GstBuffer map failed")
    try:
        raw = np.frombuffer(mapped.data, dtype=np.uint8).copy()
    finally:
        buf.unmap(mapped)
    fmt_u = fmt.upper()
    if fmt_u in ("RGB", "BGR") and raw.size >= width * height * 3:
        return raw[: width * height * 3].reshape((height, width, 3))
    if fmt_u in ("RGBA", "BGRA", "RGBX", "BGRX", "RGBx", "BGRx") and raw.size >= width * height * 4:
        return raw[: width * height * 4].reshape((height, width, 4))
    # NV12 / I420 (native): luma plane at least
    if raw.size >= width * height:
        rows = raw.size // width
        return raw[: rows * width].reshape((rows, width))
    raise RuntimeError(f"decoded buffer too small for {fmt} {width}x{height}")


def _caps_wh(sample) -> tuple[int, int, str]:
    caps = sample.get_caps()
    struct = caps.get_structure(0)
    _ok_w, width = struct.get_int("width")
    _ok_h, height = struct.get_int("height")
    fmt = struct.get_string("format") or "RGB"
    return int(width), int(height), fmt


def _coded_prefix(path: Path) -> str:
    loc = _gst.quote_location(path)
    src = f"filesrc location={loc} ! "
    parse = "h264parse ! " if _gst.have_factory("h264parse") else ""
    if _is_annexb(path):
        return src + parse
    if _gst.have_factory("qtdemux"):
        return src + "qtdemux ! " + parse
    if _gst.have_factory("parsebin"):
        return src + "parsebin ! "
    return src + parse


def _download_chains(host_fmt: str) -> list[str]:
    """VAMemory → host. Try VA VPP first, then nvvideoconvert, then software."""
    chains: list[str] = []
    if _gst.have_factory("vapostproc") and _gst.have_factory("videoconvert"):
        chains.append(f"vapostproc ! videoconvert ! video/x-raw,format={host_fmt}")
        chains.append("vapostproc ! videoconvert")
    if _gst.have_factory("nvvideoconvert"):
        chains.append(f"nvvideoconvert ! video/x-raw,format={host_fmt}")
        chains.append("nvvideoconvert")
    if _gst.have_factory("videoconvert"):
        chains.append(f"videoconvert ! video/x-raw,format={host_fmt}")
        chains.append("videoconvert")
    chains.append("")
    out: list[str] = []
    seen: set[str] = set()
    for c in chains:
        if c not in seen:
            seen.add(c)
            out.append(c)
    return out


def _launch_candidates(path: Path, host_fmt: str) -> list[str]:
    if not _gst.have_factory("nvv4l2decoder"):
        raise RuntimeError(
            "nvv4l2decoder factory missing (build gstnvv4l2dec and set GST_PLUGIN_PATH)"
        )
    prefix = _coded_prefix(path)
    dec = "nvv4l2decoder name=nvdec hw-decode=true"
    sink = "appsink name=sink sync=false max-buffers=8 drop=false emit-signals=false"
    descs = []
    for dl in _download_chains(host_fmt):
        mid = f" ! {dl}" if dl else ""
        descs.append(f"{prefix}{dec}{mid} ! {sink}")
    return descs


class PyNvDecoder:
    """Decode an H.264 annex-B or container file through nvv4l2decoder.

    Constructor matches VPF / PyNvVideoCodec file-based usage::

        dec = PyNvDecoder("clip.h264", gpu_id=0)
        frame = dec.DecodeSingleFrame()  # HxWx3 uint8 RGB (host)
    """

    def __init__(
        self,
        enc_file_path,
        gpu_id=0,
        cuda_context=0,
        cuda_stream=0,
        usedevicememory=False,
        use_device_memory=None,
        output_color_type="rgb",
        **_kwargs,
    ):
        del gpu_id, cuda_context, cuda_stream, usedevicememory, use_device_memory
        self._path = Path(enc_file_path)
        if not self._path.is_file():
            raise FileNotFoundError(str(self._path))
        fmt = "RGB"
        octype = str(output_color_type).lower()
        if octype in ("native", "nv12"):
            fmt = "NV12"
        elif octype in ("rgba",):
            fmt = "RGBA"
        Gst = _gst.ensure_gst()
        self._pipeline = None
        self._sink = None
        self._width = 0
        self._height = 0
        self._pixfmt = fmt
        self._pending = None
        self._eos = False
        last_err: Exception | str | None = None
        for desc in _launch_candidates(self._path, fmt):
            try:
                pipeline = Gst.parse_launch(desc)
            except Exception as exc:
                last_err = exc
                continue
            self._pipeline = pipeline
            self._sink = pipeline.get_by_name("sink")
            self._eos = False
            if self._sink is None:
                _gst.set_null(pipeline)
                self._pipeline = None
                last_err = RuntimeError("appsink missing from decode pipeline")
                continue
            try:
                _gst.set_playing(pipeline)
                sample = self._pull(timeout_s=15)
            except Exception as exc:
                last_err = exc
                _gst.set_null(pipeline)
                self._pipeline = None
                self._sink = None
                continue
            if sample is None:
                last_err = self._bus_error() or "no decoded frames"
                _gst.set_null(pipeline)
                self._pipeline = None
                self._sink = None
                continue
            self._width, self._height, self._pixfmt = _caps_wh(sample)
            self._pending = sample
            return
        raise RuntimeError(f"no decoded frames from {self._path}: {last_err}")

    def _bus_error(self) -> str | None:
        Gst = _gst.ensure_gst()
        if self._pipeline is None:
            return None
        bus = self._pipeline.get_bus()
        msg = bus.pop_filtered(Gst.MessageType.ERROR)
        if msg is None:
            return None
        err, dbg = msg.parse_error()
        return f"{err.message} ({dbg})"

    def _pull(self, timeout_s: float = 5):
        Gst = _gst.ensure_gst()
        if self._eos or self._sink is None or self._pipeline is None:
            return None
        bus = self._pipeline.get_bus()
        deadline = time.monotonic() + timeout_s
        while time.monotonic() < deadline:
            sample = self._sink.emit("try-pull-sample", int(0.25 * Gst.SECOND))
            if sample is not None:
                return sample
            msg = bus.pop_filtered(Gst.MessageType.ERROR | Gst.MessageType.EOS)
            if msg is None:
                continue
            if msg.type == Gst.MessageType.ERROR:
                err, dbg = msg.parse_error()
                self._eos = True
                raise RuntimeError(f"{err.message} ({dbg})")
            sample = self._sink.emit("try-pull-sample", 0)
            self._eos = True
            return sample
        return None

    def Width(self) -> int:
        return int(self._width)

    def Height(self) -> int:
        return int(self._height)

    def GetWidth(self) -> int:
        return self.Width()

    def GetHeight(self) -> int:
        return self.Height()

    def GetPixelFormat(self) -> str:
        return str(self._pixfmt)

    def DecodeSingleFrame(self):
        sample = self._pending
        self._pending = None
        if sample is None:
            sample = self._pull()
        if sample is None:
            return None
        return _sample_to_ndarray(sample)

    def get_batch_frames(self, batch_size: int):
        out = []
        n = int(batch_size)
        for _ in range(max(n, 0)):
            fr = self.DecodeSingleFrame()
            if fr is None:
                break
            out.append(fr)
        return out

    def get_stream_metadata(self):
        return {
            "width": self.Width(),
            "height": self.Height(),
            "codec": "h264",
            "num_frames": 0,
        }

    def __iter__(self):
        return self

    def __next__(self):
        fr = self.DecodeSingleFrame()
        if fr is None:
            raise StopIteration
        return fr

    def close(self):
        if getattr(self, "_pipeline", None) is not None:
            _gst.set_null(self._pipeline)
            self._pipeline = None
            self._sink = None
            self._pending = None
            self._eos = True

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        self.close()
        return False

    def __del__(self):
        try:
            self.close()
        except Exception:
            pass


SimpleDecoder = PyNvDecoder


def CreateDecoder(*args, **kwargs):
    """File-based decoder. Path positional or ``enc_file_path=``."""
    if args and not isinstance(args[0], (int, type(None))):
        return PyNvDecoder(*args, **kwargs)
    path = kwargs.pop("enc_file_path", None)
    if path is None:
        raise TypeError(
            "CreateDecoder v1 is file-based: pass a path or enc_file_path= "
            "(packet API without a file is out of this subset)"
        )
    return PyNvDecoder(path, **kwargs)
