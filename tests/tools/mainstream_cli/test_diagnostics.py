#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import json
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools" / "mainstream_cli"))

from mainstream_cli.diagnose import write_bundle  # noqa: E402


class DiagnosticBundleContractTest(unittest.TestCase):
    def test_bundle_contains_only_redacted_reports(self) -> None:
        report = {
            "schema": "mainstream.diagnose.v1",
            "checks": [
                {
                    "id": "project.uri",
                    "status": "warn",
                    "message": "rtsp://alice:secret@camera/live?token=abc123",
                    "remedy": "Check /home/alice/project",
                }
            ],
            "summary": {"failures": 0, "warnings": 1},
        }
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "support.zip"
            write_bundle(path, report)
            with zipfile.ZipFile(path) as bundle:
                self.assertEqual(
                    set(bundle.namelist()), {"diagnose.json", "diagnose.txt", "README.txt"}
                )
                serialized = bundle.read("diagnose.json").decode()
                text = bundle.read("diagnose.txt").decode()
            for content in (serialized, text):
                self.assertNotIn("alice:secret", content)
                self.assertNotIn("abc123", content)
                self.assertNotIn("/home/alice", content)
            self.assertEqual(json.loads(serialized)["schema"], "mainstream.diagnose.v1")


if __name__ == "__main__":
    unittest.main()
