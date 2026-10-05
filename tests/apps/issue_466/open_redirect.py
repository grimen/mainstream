#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Map the unmodified MaskTracker config's closed paths, then launch the observer.

argv: redirect observer app -c config trace open-tracker-so open-yml clip

The sample config bytes stay on disk. MAINSTREAM_SAMPLE_ROOT rewrites only the
/opt/nvidia/deepstream/deepstream prefix inside this process tree. The clip
argument must be the file the config uri already names.
"""

from __future__ import annotations

import hashlib
import os
import sys
import tempfile
from pathlib import Path


CLOSED_PREFIX = "/opt/nvidia/deepstream/deepstream"
CLOSED_TRACKER = CLOSED_PREFIX + "/lib/libnvds_nvmultiobjecttracker.so"
CLOSED_YML = (
    CLOSED_PREFIX + "/samples/configs/deepstream-app/config_tracker_MaskTracker.yml"
)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def config_clip(config: Path) -> Path:
    uri = None
    for line in config.read_text().splitlines():
        text = line.split("#", 1)[0].strip()
        if text.startswith("uri=file://"):
            uri = text[len("uri=file://") :]
            break
    if not uri:
        raise SystemExit("config has no file uri")
    return (config.parent / uri).resolve()


def main() -> int:
    if len(sys.argv) != 9 or sys.argv[3] != "-c":
        raise SystemExit(
            "usage: open_redirect.py observer app -c config trace tracker yml clip"
        )
    observer, app, config, trace, tracker, yml, clip = (
        Path(sys.argv[1]),
        Path(sys.argv[2]),
        Path(sys.argv[4]),
        Path(sys.argv[5]),
        Path(sys.argv[6]).resolve(),
        Path(sys.argv[7]).resolve(),
        Path(sys.argv[8]).resolve(),
    )
    for path in (observer, app, config, tracker, yml, clip):
        if not path.is_file():
            raise SystemExit(f"redirect input missing: {path}")
    opened = config_clip(config)
    if not opened.is_file() or sha256(opened) != sha256(clip):
        raise SystemExit(f"config uri {opened} is not the pinned clip {clip}")
    if str(tracker) == CLOSED_TRACKER:
        raise SystemExit("refusing the closed tracker path")

    root = Path(tempfile.mkdtemp(prefix="issue466-sample-"))
    lib = root / "lib" / Path(CLOSED_TRACKER).name
    yml_dest = root / CLOSED_YML[len(CLOSED_PREFIX) + 1 :]
    lib.parent.mkdir(parents=True, exist_ok=True)
    yml_dest.parent.mkdir(parents=True, exist_ok=True)
    lib.symlink_to(tracker)
    yml_dest.symlink_to(yml)

    env = os.environ.copy()
    env["MAINSTREAM_SAMPLE_ROOT"] = str(root)
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    env.pop("HIP_VISIBLE_DEVICES", None)
    os.execve(sys.executable, [sys.executable, str(observer), *sys.argv[2:]], env)


if __name__ == "__main__":
    sys.exit(main())
