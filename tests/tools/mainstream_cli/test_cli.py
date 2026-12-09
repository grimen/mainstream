#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Black-box contract tests for the user CLI, derived from its documented contract."""

from __future__ import annotations

import json
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
LAUNCHER = REPO / "mainstream"


def cli(*args: str, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(LAUNCHER), *args],
        cwd=cwd or REPO,
        capture_output=True,
        text=True,
        timeout=30,
        check=False,
    )


class CliContractTest(unittest.TestCase):
    def test_help_lists_user_workflows(self) -> None:
        result = cli("--help")
        self.assertEqual(result.returncode, 0, result.stderr)
        for command in ("quickstart", "create", "migrate", "diagnose", "benchmark", "run"):
            self.assertIn(command, result.stdout)

    def test_create_video_project_is_portable_and_explicit_about_inference(self) -> None:
        with tempfile.TemporaryDirectory(prefix="mainstream cli ") as tmp:
            project = Path(tmp) / "my video"
            result = cli("create", str(project), "--template", "video")
            self.assertEqual(result.returncode, 0, result.stderr)
            manifest = (project / "mainstream.toml").read_text()
            config = (project / "pipeline.txt").read_text()
            readme = (project / "README.md").read_text()
            self.assertIn('template = "video"', manifest)
            self.assertIn('config = "pipeline.txt"', manifest)
            self.assertIn("[streammux]", config)
            self.assertIn("[sink0]", config)
            self.assertNotIn("[primary-gie]", config)
            self.assertIn("no inference", readme.lower())
            for path in project.rglob("*"):
                if path.is_file():
                    self.assertNotIn(str(REPO), path.read_text(), str(path))

    def test_create_detect_project_has_real_onnx_configuration(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp) / "detector"
            result = cli("create", str(project), "--template", "detect")
            self.assertEqual(result.returncode, 0, result.stderr)
            pgie = (project / "pgie.txt").read_text()
            pipeline = (project / "pipeline.txt").read_text()
            self.assertIn("onnx-file=models/yolo11n.onnx", pgie)
            self.assertIn("num-detected-classes=80", pgie)
            self.assertIn("config-file-path=pgie.txt", pipeline)
            self.assertTrue((project / "assets" / "person.jpg").is_file())
            self.assertTrue((project / "labels.txt").is_file())

    def test_create_refuses_nonempty_destination_without_overwrite(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp) / "existing"
            project.mkdir()
            sentinel = project / "keep.txt"
            sentinel.write_text("keep")
            result = cli("create", str(project), "--template", "video")
            self.assertEqual(result.returncode, 1)
            self.assertEqual(sentinel.read_text(), "keep")
            self.assertFalse((project / "mainstream.toml").exists())

    def test_create_json_is_versioned(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            result = cli("--json", "create", str(Path(tmp) / "json-project"), "--template", "video")
            self.assertEqual(result.returncode, 0, result.stderr)
            report = json.loads(result.stdout)
            self.assertEqual(report["schema"], "mainstream.result.v1")
            self.assertEqual(report["command"], "create")
            self.assertTrue(report["ok"])

    def test_noninteractive_quickstart_requires_consent_without_creating_project(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp) / "quickstart"
            result = cli("quickstart", str(project))
            self.assertEqual(result.returncode, 2)
            self.assertFalse(project.exists())
            self.assertIn("--yes", result.stderr)

    def test_diagnose_without_project_returns_structured_checks(self) -> None:
        result = cli("--json", "diagnose")
        self.assertIn(result.returncode, (0, 1), result.stderr)
        report = json.loads(result.stdout)
        self.assertEqual(report["schema"], "mainstream.diagnose.v1")
        self.assertIsInstance(report["checks"], list)
        self.assertTrue(report["checks"])
        for check in report["checks"]:
            self.assertIn(check["status"], ("pass", "warn", "fail"))
            self.assertTrue(check["id"])
            if check["status"] == "fail":
                self.assertTrue(check["remedy"])


if __name__ == "__main__":
    unittest.main()
