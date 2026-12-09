"""Pin the open sample/config contract independent of optional AMD execution."""

import hashlib
import json
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
MANIFEST = json.loads((ROOT / "tests/fixtures/masktracker/manifest.json").read_text())


class SourceProvenance(unittest.TestCase):
    def test_open_source_hashes(self):
        for relative, expected in MANIFEST["source_sha256"].items():
            with self.subTest(path=relative):
                self.assertEqual(
                    hashlib.sha256((ROOT / relative).read_bytes()).hexdigest(), expected
                )

    def test_config_enables_mask_display_and_tracker(self):
        config = (
            ROOT
            / "examples/nvidia/deepstream_reference_apps/deepstream-masktracker/configs/deepstream_app_source1.txt"
        ).read_text()
        self.assertIn("display-mask=1", config)
        self.assertIn("config_tracker_MaskTracker.yml", config)
        self.assertIn(
            "ll-lib-file=/opt/nvidia/deepstream/deepstream/lib/libnvds_nvmultiobjecttracker.so",
            config,
        )
        self.assertIn("kitti-track-output-dir=track_results", config)

    def test_acceptance_does_not_inject_process_hooks(self):
        observer = (ROOT / "tests/apps/masktracker/trace_observer.py").read_text()
        cmake = (ROOT / "tests/apps/masktracker/CMakeLists.txt").read_text()
        self.assertNotIn("LD_PRELOAD", observer)
        self.assertNotIn("metadata_tap", cmake)
