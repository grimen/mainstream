#!/usr/bin/env python3
import subprocess
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


class IpcDmabufContract(unittest.TestCase):
    def test_cpu_check(self):
        result = subprocess.run(
            ["python3", str(HERE / "harness.py"), "cpu-check"],
            cwd=ROOT,
            text=True,
            capture_output=True,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("CPU_OK issue=449", result.stdout)

    def test_shipped_config_stays_nvidia(self):
        text = (
            ROOT / "src/apps/sample_apps/deepstream-ipc-test/dsipctest_pgie_config.txt"
        ).read_text()
        self.assertIn("resnet18_trafficcamnet_pruned.onnx", text)
        self.assertNotIn("yolo11n", text)


if __name__ == "__main__":
    unittest.main()
