# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""GStreamer helpers for the PyNvVideoCodec subset (nvv4l2decoder / nvv4l2h264enc)."""

from __future__ import annotations

import os
from pathlib import Path

_GST = None
_INIT = False

PLUGIN_SO = (
    "gstnvv4l2dec.so",
    "gstnvv4l2enc.so",
    "gstnvvideoconvert.so",
)


def repo_root() -> Path:
    return Path(__file__).resolve().parents[3]


def plugin_dirs() -> list[str]:
    dirs: list[str] = []
    env = os.environ.get("GST_PLUGIN_PATH", "")
    dirs.extend(p for p in env.split(os.pathsep) if p)
    dirs.append(str(repo_root() / "build" / "gst-plugins"))
    out: list[str] = []
    seen: set[str] = set()
    for d in dirs:
        if d not in seen:
            seen.add(d)
            out.append(d)
    return out


def _prepend_plugin_path() -> None:
    extra = [d for d in plugin_dirs() if os.path.isdir(d)]
    if not extra:
        return
    cur = os.environ.get("GST_PLUGIN_PATH", "")
    parts = [p for p in cur.split(os.pathsep) if p]
    merged = []
    seen = set()
    for p in extra + parts:
        if p not in seen:
            seen.add(p)
            merged.append(p)
    os.environ["GST_PLUGIN_PATH"] = os.pathsep.join(merged)


def gst():
    global _GST
    if _GST is not None:
        return _GST
    import gi

    gi.require_version("Gst", "1.0")
    from gi.repository import Gst

    _GST = Gst
    return Gst


def ensure_gst():
    """Init GStreamer with gstnvv4l2* on GST_PLUGIN_PATH (safe to call twice)."""
    global _INIT
    Gst = gst()
    _prepend_plugin_path()
    if not Gst.is_initialized():
        Gst.init(None)
    if not _INIT:
        for d in plugin_dirs():
            for name in PLUGIN_SO:
                path = os.path.join(d, name)
                if os.path.isfile(path):
                    try:
                        Gst.Plugin.load_file(path)
                    except Exception:  # noqa: BLE001 — already in registry is fine
                        pass
        _INIT = True
    return Gst


def have_factory(name: str) -> bool:
    Gst = ensure_gst()
    return Gst.ElementFactory.find(name) is not None


def quote_location(path: str | os.PathLike) -> str:
    text = str(path).replace("\\", "\\\\").replace('"', '\\"')
    return f'"{text}"'


def wait_eos_or_error(pipeline, timeout_s: float = 20):
    Gst = ensure_gst()
    bus = pipeline.get_bus()
    msg = bus.timed_pop_filtered(
        int(timeout_s * Gst.SECOND),
        Gst.MessageType.EOS | Gst.MessageType.ERROR,
    )
    if msg is None:
        return "timeout", None
    if msg.type == Gst.MessageType.ERROR:
        err, dbg = msg.parse_error()
        return "error", f"{err.message} ({dbg})"
    return "eos", None


def set_playing(pipeline):
    Gst = ensure_gst()
    ret = pipeline.set_state(Gst.State.PLAYING)
    if ret == Gst.StateChangeReturn.FAILURE:
        raise RuntimeError("GStreamer PLAYING failed")
    return ret


def set_null(pipeline):
    Gst = ensure_gst()
    pipeline.set_state(Gst.State.NULL)
