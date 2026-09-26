#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Flow.publish contract from the unmodified test4/test5 Python samples."""

from __future__ import annotations

import json
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "src" / "bindings"))


def main() -> int:
    try:
        import gi

        gi.require_version("Gst", "1.0")
        from gi.repository import Gst
    except (ImportError, ValueError, OSError):
        print("SKIP GStreamer Python bindings unavailable")
        return 0

    from pyservicemaker import Buffer, BufferProvider, Flow, Pipeline

    Gst.init(None)
    missing = [
        name
        for name in ("nvstreammux", "nvvideoconvert", "nvmsgconv", "nvmsgbroker")
        if Gst.ElementFactory.find(name) is None
    ]
    if missing:
        print("SKIP missing GStreamer factories: " + ", ".join(missing))
        return 0

    class Frames(BufferProvider):
        def __init__(self):
            super().__init__()
            self.width = 160
            self.height = 120
            self.format = "RGB"
            self.n = 0

        def generate(self, size):
            _ = size
            if self.n >= 3:
                return Buffer()
            self.n += 1
            return Buffer(bytes([self.n * 40]) * (self.width * self.height * 3))

    with tempfile.TemporaryDirectory(prefix="psm-publish-") as tmp:
        pipeline = Pipeline("sample-publish")
        flow = Flow(pipeline).inject([Frames()]).batch(width=160, height=120)
        flow.publish(msg_broker_conn_str="file:" + tmp, topic="test4app", sync=False)
        flow(timeout_s=20)
        payload_path = Path(tmp) / "test4app"
        assert payload_path.is_file(), "test4/test5 Flow.publish produced no broker file"
        lines = [json.loads(line) for line in payload_path.read_text().splitlines()]
        assert lines, "test4/test5 Flow.publish produced no payload"
        assert any(isinstance(line, dict) for line in lines), "payload is not JSON metadata"
        print(f"pyservicemaker Flow.publish wrote {len(lines)} JSON payloads")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
