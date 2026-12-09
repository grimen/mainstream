# SPDX-License-Identifier: Apache-2.0
import json
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from observed import execute


class ExecutionTests(unittest.TestCase):
    def test_scopes_pid_preserves_output_hashes_and_stops_timed_out_child(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            artifact = root / "input"
            artifact.write_text("fixed")
            with patch("observed.telemetry", return_value={"unavailable": True}):
                good = execute(
                    [sys.executable, "-c", 'print("finite result")'],
                    "amd",
                    root / "good.log",
                    3,
                    [artifact],
                )
                self.assertEqual(good["returncode"], 0)
                self.assertTrue(good["artifacts_unchanged"])
                self.assertIn("finite result", (root / "good.log").read_text())
                self.assertTrue(all(good["files_sha256"].values()))
                samples = [
                    json.loads(line)
                    for line in (root / "good.resources.jsonl").read_text().splitlines()
                ]
                self.assertTrue(samples)
                self.assertTrue(all(s["pid"] == good["pid"] for s in samples))
                timed = execute(
                    [sys.executable, "-c", "import time; time.sleep(20)"],
                    "amd",
                    root / "timed.log",
                    0.1,
                )
                self.assertTrue(timed["timeout"])
                self.assertNotEqual(timed["returncode"], 0)
                self.assertLess(timed["wall_seconds"], 5)


if __name__ == "__main__":
    unittest.main()
