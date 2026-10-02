#!/usr/bin/env python3
"""CPU contract for the image-decode sample. No device work."""

import subprocess
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
CONFIG = (
    ROOT / "src/apps/sample_apps/deepstream-image-decode-test/dstest_image_decode_pgie_config.txt"
)


class ImageDecodeContract(unittest.TestCase):
    def test_cpu_check(self):
        proc = subprocess.run(
            ["python3", str(HERE / "harness.py"), "cpu-check"],
            cwd=ROOT,
            text=True,
            capture_output=True,
            check=False,
        )
        self.assertEqual(proc.returncode, 0, proc.stdout + proc.stderr)
        self.assertIn("CPU_OK issue=451", proc.stdout)

    def test_shipped_config_keeps_nvidia_model(self):
        text = CONFIG.read_text()
        self.assertIn(
            "onnx-file=/opt/nvidia/deepstream/deepstream/samples/models/Primary_Detector/"
            "resnet18_trafficcamnet_pruned.onnx",
            text,
        )
        self.assertNotIn("yolo11n.onnx", text)


if __name__ == "__main__":
    unittest.main()
