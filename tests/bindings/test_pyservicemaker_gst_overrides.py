#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""pyservicemaker under the gst-python overrides.

DeepStream's Python setup installs gst-python (python3-gst-1.0,
deepstream_python_apps bindings/README.md), so its ``gi.overrides.Gst`` is
active in a DS environment. Its ``Gst.Bin.add(*elements)`` returns ``None``
and raises ``Gst.AddError`` when an element cannot be added; without the
overrides ``Gst.Bin.add`` returns a bool. ``Pipeline.add`` must accept both:
a successful add under the overrides is not an error, and a refused add
(duplicate name) still fails.

The bin's ``add`` is replaced with that documented override behaviour, so the
case runs whether or not gst-python is installed.
"""

from __future__ import annotations

import sys
from pathlib import Path

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "src" / "bindings"))


def skip(msg):
    print(f"SKIP {msg}")
    sys.exit(0)


class AddError(Exception):
    """Stands in for gst-python's Gst.AddError."""


def main() -> int:
    try:
        import gi

        gi.require_version("Gst", "1.0")
        from gi.repository import Gst
    except (ImportError, ValueError, OSError):
        skip("no gi/GStreamer Python bindings")
    Gst.init(None)
    if Gst.ElementFactory.find("queue") is None:
        skip("coreelements (queue) missing")
    from pyservicemaker import Pipeline

    pipeline = Pipeline("gst-overrides")
    gst_bin = pipeline.gst
    plain_add = Gst.Bin.add

    class OverrideBin:
        """gst-python Gst.Bin.add: None on success, AddError on refusal."""

        def __getattr__(self, name):
            return getattr(gst_bin, name)

        def add(self, *elements):
            for element in elements:
                # With gst-python installed, Gst.Bin.add is already the
                # override (None, or its own AddError); without it, a bool.
                if plain_add(gst_bin, element) is False:
                    raise AddError(element)
            return None

    pipeline._bin = OverrideBin()
    failures = 0
    try:
        pipeline.add("queue", "q0")
    except Exception as error:  # noqa: BLE001
        print(f"FAIL: add under the gst-python overrides raised: {error!r}", file=sys.stderr)
        failures += 1
    if gst_bin.get_by_name("q0") is None:
        print("FAIL: q0 is not in the bin", file=sys.stderr)
        failures += 1
    try:
        pipeline.add("queue", "q0")
    except Exception:  # noqa: BLE001
        pass
    else:
        print("FAIL: a duplicate element name was accepted", file=sys.stderr)
        failures += 1
    if failures:
        return 1
    print("pyservicemaker Pipeline.add works under the gst-python overrides")
    return 0


if __name__ == "__main__":
    sys.exit(main())
