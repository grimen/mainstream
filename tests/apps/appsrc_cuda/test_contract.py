# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""CPU contract for the appsrc CUDA sample. Does not open a GPU."""

import subprocess
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]


class Contract(unittest.TestCase):
    def test_cpu_check(self):
        result = subprocess.run(
            ["python3", str(HERE / "harness.py"), "cpu-check"],
            cwd=ROOT,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            check=False,
        )
        self.assertEqual(result.returncode, 0, result.stdout)
        self.assertIn("PASS: cpu contract", result.stdout)

    def test_frame_bytes(self):
        self.assertEqual(640 * 640 * 4, 1638400)
        self.assertEqual(640 * 640 * 3 // 2, 614400)


if __name__ == "__main__":
    unittest.main()
