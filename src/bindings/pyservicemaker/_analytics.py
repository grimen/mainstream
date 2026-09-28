# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Read analytics C++ user meta through the read-only C bridge."""

from __future__ import annotations

import ctypes
import json
from pathlib import Path
from types import SimpleNamespace

_bridge = None


def _load():
    global _bridge
    if _bridge is None:
        files = list((Path(__file__).parent / "_shim").glob("*analytics_meta_bridge*"))
        if not files:
            raise ImportError("analytics_meta_bridge shared library not built (run cmake)")
        lib = ctypes.CDLL(str(files[0]))
        for name in ("mainstream_analytics_obj_json", "mainstream_analytics_frame_json"):
            fn = getattr(lib, name)
            fn.argtypes = [ctypes.c_void_p]
            fn.restype = ctypes.c_char_p
        _bridge = lib
    return _bridge


class AnalyticsUserMetadata:
    def __init__(self, ptr, kind):
        self._ptr = ptr
        self._kind = kind

    def _snapshot(self):
        fn = getattr(_load(), f"mainstream_analytics_{self._kind}_json")
        data = fn(self._ptr)
        if data is None:
            raise RuntimeError("analytics user metadata is null")
        return SimpleNamespace(**json.loads(data))

    def as_nvdsanalytics_obj(self):
        if self._kind != "obj":
            raise TypeError("expected object analytics user metadata")
        return self._snapshot()

    def as_nvdsanalytics_frame(self):
        if self._kind != "frame":
            raise TypeError("expected frame analytics user metadata")
        return self._snapshot()
