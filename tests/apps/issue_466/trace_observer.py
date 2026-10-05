#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Launch the unchanged app and join tracker metadata with the SAM2 counter.

argv: observer app -c config trace open-tracker-so open-yml clip

The clip and yml are checked by the redirect. This process records object
metadata from the nvtracker probe and the counter file the tracker writes
after each successful memory-graph run.
"""

from __future__ import annotations

import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

OBJ_RE = re.compile(
    r"ISSUE466_OBJ frame=(?P<frame>\d+) id=(?P<id>\d+) "
    r"left=(?P<left>-?\d+(?:\.\d+)?) top=(?P<top>-?\d+(?:\.\d+)?) "
    r"width=(?P<width>-?\d+(?:\.\d+)?) height=(?P<height>-?\d+(?:\.\d+)?) "
    r"mw=(?P<mw>\d+) mh=(?P<mh>\d+) positive=(?P<positive>-?\d+) "
    r"b0=(?P<b0>-?\d+) b1=(?P<b1>-?\d+) b2=(?P<b2>-?\d+) b3=(?P<b3>-?\d+)"
)
FRAME_RE = re.compile(r"ISSUE466_FRAME frame=(\d+)")


def parse_capture(text: str) -> list[dict]:
    frames: dict[int, dict] = {}
    order: list[int] = []
    for line in text.splitlines():
        obj = OBJ_RE.search(line)
        if obj:
            frame = int(obj.group("frame"))
            if frame not in frames:
                frames[frame] = {"frame": frame, "objects": []}
                order.append(frame)
            frames[frame]["objects"].append(
                {
                    "id": int(obj.group("id")),
                    "bbox": [
                        float(obj.group("left")),
                        float(obj.group("top")),
                        float(obj.group("width")),
                        float(obj.group("height")),
                    ],
                    "mask": {
                        "width": int(obj.group("mw")),
                        "height": int(obj.group("mh")),
                        "positive_pixels": int(obj.group("positive")),
                        "active_bounds": [
                            int(obj.group("b0")),
                            int(obj.group("b1")),
                            int(obj.group("b2")),
                            int(obj.group("b3")),
                        ],
                    },
                }
            )
            continue
        mark = FRAME_RE.search(line)
        if mark:
            frame = int(mark.group(1))
            if frame not in frames:
                frames[frame] = {"frame": frame, "objects": []}
                order.append(frame)
    return [frames[n] for n in order]


def main() -> int:
    if len(sys.argv) != 8 or sys.argv[2] != "-c":
        raise SystemExit("usage: trace_observer.py app -c config trace tracker yml clip")
    app = Path(sys.argv[1])
    config = Path(sys.argv[3])
    trace = Path(sys.argv[4])
    tap = os.environ.get("ISSUE466_METADATA_TAP")
    if not app.is_file() or not config.is_file() or not tap or not Path(tap).is_file():
        raise SystemExit("observer missing app, config, or metadata tap")
    if trace.exists():
        raise SystemExit("trace already exists")

    status = Path(tempfile.mkstemp(prefix="issue466-sam2-", suffix=".json")[1])
    status.unlink()
    env = os.environ.copy()
    env["ISSUE466_SAM2_STATUS"] = str(status)
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["LD_PRELOAD"] = tap + (":" + env["LD_PRELOAD"] if env.get("LD_PRELOAD") else "")
    result = subprocess.run(
        [str(app), "-c", str(config)],
        cwd=str(config.parent),
        env=env,
        text=True,
        capture_output=True,
        check=False,
    )
    sys.stderr.write(result.stderr)
    sys.stderr.write(result.stdout)
    if result.returncode != 0:
        raise SystemExit(f"deepstream-app exited {result.returncode}")
    if "Received EOS" not in result.stdout and "Received EOS" not in result.stderr:
        raise SystemExit("deepstream-app did not report EOS")
    if not status.is_file():
        raise SystemExit("tracker did not write a SAM2 status file")
    state = json.loads(status.read_text())
    capture = {
        "origin": "deepstream-app:deepstream-masktracker",
        "backend": state.get("backend"),
        "loaded_tracker": {
            "resolved_path": state.get("resolved_path"),
            "sha256": state.get("sha256"),
        },
        "sam2_memory_updates": state.get("sam2_memory_updates"),
        "frames": parse_capture(result.stdout + "\n" + result.stderr),
        "eos": True,
    }
    trace.write_text(json.dumps(capture))
    print(
        f"observer: frames={len(capture['frames'])} "
        f"updates={capture['sam2_memory_updates']} backend={capture['backend']}"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
