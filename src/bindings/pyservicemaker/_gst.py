# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""GStreamer helpers for pyservicemaker (GST_PLUGIN_PATH factories)."""

from __future__ import annotations

import os
from pathlib import Path

_GST = None
_INIT = False

PLUGIN_SO = (
    "gstnvmultistream.so",
    "gstnvvideoconvert.so",
    "gstnvdsosd.so",
    "gstnvinfer.so",
    "gstnvv4l2dec.so",
    "gstnvurisrcbin.so",
    "gstnveglglessink.so",
    "gstnvtracker.so",
    "gstnvdsanalytics.so",
    "gstnvmsgconv.so",
    "gstnvmsgbroker.so",
    "gstnvmultistreamtiler.so",
)

# NVIDIA sample bins → factories we actually ship.
FACTORY_ALIASES = {
    "nvosdbin": "nvdsosd",
    "nvdsosdbin": "nvdsosd",
    "nvinferbin": "nvinfer",
    # Logging has no effect on the frame path when the optional DS logger is absent.
    "nvdslogger": "identity",
}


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
    seen: set[str] = set()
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


def resolve_factory(name: str) -> str:
    Gst = ensure_gst()
    if Gst.ElementFactory.find(name) is not None:
        return name
    alias = FACTORY_ALIASES.get(name)
    if alias and Gst.ElementFactory.find(alias) is not None:
        return alias
    return name


def hyphen(key: str) -> str:
    return str(key).replace("_", "-")
