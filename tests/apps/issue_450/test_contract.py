#!/usr/bin/env python3
import subprocess
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


class Issue450Contract(unittest.TestCase):
    def test_cpu_check(self):
        result = subprocess.run(
            ["python3", str(HERE / "harness.py"), "cpu-check"],
            cwd=ROOT,
            text=True,
            capture_output=True,
        )
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn("CPU_OK issue=450", result.stdout)

    def test_shipped_config_keeps_surfaces(self):
        text = (
            ROOT / "src/apps/sample_apps/deepstream-dewarper-test/config_dewarper.txt"
        ).read_text()
        self.assertIn("aisle-calibration-file=csv_files/nvaisle_2M.csv", text)
        self.assertIn("[surface0]", text)
        self.assertIn("[surface3]", text)
        self.assertNotIn("output-width=", text)


if __name__ == "__main__":
    unittest.main()
