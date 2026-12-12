#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import shutil
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools" / "mainstream_cli"))

from mainstream_cli.media import _encode_clip  # noqa: E402
from mainstream_cli.project import create_project  # noqa: E402
from mainstream_cli.runtime import Runtime  # noqa: E402


def _runtime(tmp: Path) -> Runtime:
    # The clip uses system elements only. An empty plugin directory keeps the
    # test-only stubs of a build tree under REPO/build (GStreamer scans plugin
    # paths recursively; tests/apps/sample_test1 registers an "h264parse"
    # stub) from shadowing the system plugins.
    plugins = tmp / "plugins"
    plugins.mkdir()
    return Runtime(REPO, REPO / "build", REPO / "deepstream-app", plugins)


@unittest.skipUnless(shutil.which("gst-launch-1.0"), "GStreamer tools required")
class DemoMediaContractTest(unittest.TestCase):
    def test_detection_clip_is_bounded_and_nonempty(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            project = create_project(Path(tmp) / "detect", "detect")
            runtime = _runtime(Path(tmp))
            _encode_clip(project, runtime)
            clip = project.root / "assets" / "person.h264"
            self.assertTrue(clip.is_file())
            self.assertGreater(clip.stat().st_size, 1000)

    def test_cpu_video_clip_is_bounded_and_nonempty(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            project = create_project(Path(tmp) / "video", "video")
            runtime = _runtime(Path(tmp))
            _encode_clip(project, runtime)
            clip = project.root / "assets" / "demo.h264"
            self.assertTrue(clip.is_file())
            self.assertGreater(clip.stat().st_size, 1000)


if __name__ == "__main__":
    unittest.main()
