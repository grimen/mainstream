#!/usr/bin/env python3
"""Generate clean-room high-contrast can-axis stand-ins; no VPI source or binary."""

import hashlib
import json
import math
from pathlib import Path

ROOT = Path(__file__).parent
WIDTH = HEIGHT = 64
ANGLES = [0, 45, 90]
frames = []
raw = bytearray()
for index, angle in enumerate(ANGLES):
    radians = math.radians(angle)
    dx, dy = math.cos(radians), math.sin(radians)
    image = bytearray()
    for y in range(HEIGHT):
        for x in range(WIDTH):
            along = (x - 31.5) * dx + (y - 31.5) * dy
            cross = -(x - 31.5) * dy + (y - 31.5) * dx
            image.append(32 if abs(along) <= 24 and abs(cross) <= 2 else 224)
    raw.extend(image)
    frames.append({"index": index, "angle_deg": angle})
path = ROOT / "can_axes.grey"
path.write_bytes(raw)
manifest = {
    "provenance": "clean-room deterministic axis proxy; shipped NVIDIA can media unavailable in checkout",
    "seed": 456,
    "pixel_format": "GREY",
    "width": WIDTH,
    "height": HEIGHT,
    "frame_count": len(frames),
    "raw_sha256": hashlib.sha256(raw).hexdigest(),
    "shipped_can_archive_sha256": None,
    "angle_unit": "degrees modulo 180",
    "tolerance_deg": 5.0,
    "numeric_tolerance": {"absolute": 0.001, "relative": 0.0},
    "frames": frames,
}
(ROOT / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
