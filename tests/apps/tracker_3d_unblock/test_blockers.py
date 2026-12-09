#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""The shipped tracker-3d inputs still contain the four known blockers."""

from __future__ import annotations

import hashlib
import json
import os
import pathlib
import unittest


def repo() -> pathlib.Path:
    env = os.environ.get("TRACKER_3D_UNBLOCK_REPO")
    if env:
        return pathlib.Path(env)
    return pathlib.Path(__file__).resolve().parents[3]


class ShippedBlockers(unittest.TestCase):
    def setUp(self) -> None:
        self.root = repo()
        self.sample = self.root / "src/apps/reference_apps/deepstream-tracker-3d"
        self.tracker = (self.sample / "configs/config_tracker_NvDCF_accuracy_3D.yml").read_text()
        self.app = (self.sample / "configs/deepstream_app_source1_3d_tracking.txt").read_text()
        self.manifest = json.loads(
            (self.root / "tests/fixtures/tracker_3d/manifest.json").read_text()
        )

    def test_output_convex_hull_stays_zero(self) -> None:
        self.assertIn(
            "outputConvexHull: 0 # output convex hull for each object estimated from 3D cylinder model",
            self.tracker,
        )
        self.assertNotIn("outputConvexHull: 1", self.tracker)

    def test_visual_tracker_selects_vpi_and_cuda(self) -> None:
        self.assertIn("visualTrackerType: 2", self.tracker)
        self.assertIn("vpiBackend4DcfTracker: 1", self.tracker)
        self.assertEqual(self.tracker.count("useVPICropScaler: 1"), 2)

    def test_nvidia_absolute_paths_remain(self) -> None:
        self.assertIn(
            "ll-lib-file=/opt/nvidia/deepstream/deepstream/lib/libnvds_nvmultiobjecttracker.so",
            self.app,
        )
        for needle in (
            "/opt/nvidia/deepstream/deepstream/sources/apps/sample_apps/deepstream-tracker-3d/configs/camInfo.yml",
            "/opt/nvidia/deepstream/deepstream/samples/models/Tracker/resnet50_market1501.etlt",
            "/opt/nvidia/deepstream/deepstream/samples/models/Tracker/resnet50_market1501.etlt_b100_gpu0_fp16.engine",
            "/opt/nvidia/deepstream/deepstream/samples/models/Tracker/bodypose3dnet_accuracy.onnx",
            "/opt/nvidia/deepstream/deepstream/samples/models/Tracker/bodypose3dnet_accuracy.onnx_b1_gpu0_fp16.engine",
        ):
            self.assertIn(needle, self.tracker)

    def test_shipped_bytes_match_the_467_pin(self) -> None:
        pins = self.manifest["input_sha256"]
        for relative, expected in pins.items():
            path = self.sample / relative
            actual = hashlib.sha256(path.read_bytes()).hexdigest()
            self.assertEqual(actual, expected, relative)


if __name__ == "__main__":
    unittest.main()
