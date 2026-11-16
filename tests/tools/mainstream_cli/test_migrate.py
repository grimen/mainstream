#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Migration tests based on shipped deepstream-app config semantics."""

from __future__ import annotations

import json
import subprocess
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
LAUNCHER = REPO / "mainstream"


def migrate(project: Path, *extra: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(LAUNCHER), "--json", "migrate", str(project), *extra],
        capture_output=True,
        text=True,
        timeout=30,
        check=False,
    )


class MigrationContractTest(unittest.TestCase):
    def test_dry_run_reports_blockers_and_does_not_write(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp)
            config = project / "pipeline.txt"
            original = """[source0]
enable=1
type=1
[sink0]
enable=1
type=4
[primary-gie]
enable=1
model-engine-file=/opt/nvidia/deepstream/deepstream/model.engine
msg-broker-proto-lib=/opt/nvidia/deepstream/deepstream/lib/libnvds_kafka_proto.so
"""
            config.write_text(original)
            result = migrate(project)
            self.assertEqual(result.returncode, 3, result.stderr)
            report = json.loads(result.stdout)
            self.assertEqual(report["schema"], "mainstream.migration.v1")
            kinds = {finding["kind"] for finding in report["findings"]}
            self.assertIn("unsupported-source", kinds)
            self.assertIn("unsupported-sink", kinds)
            self.assertIn("tensorrt-engine", kinds)
            self.assertIn("closed-library", kinds)
            self.assertEqual(config.read_text(), original)
            self.assertFalse((project / "mainstream.toml").exists())

    def test_apply_only_performs_safe_ini_rewrites_with_backup(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp)
            sample_root = project / "samples"
            model = sample_root / "model.onnx"
            model.parent.mkdir()
            model.write_bytes(b"onnx")
            (sample_root / "labels.txt").write_text("person\n")
            config = project / "pipeline.txt"
            original = f"""[source0]
enable=1
type=2
uri=file://{sample_root}/video.mp4
[sink0]
enable=1
type=1
[primary-gie]
enable=1
config-file=/opt/nvidia/deepstream/deepstream/pgie.txt
"""
            (sample_root / "video.mp4").write_bytes(b"video")
            (sample_root / "pgie.txt").write_text(
                "[property]\nonnx-file=model.onnx\nlabelfile-path=labels.txt\n"
            )
            config.write_text(original)
            result = migrate(
                project, "--apply", "--sample-root", str(sample_root), "--ds-version", "9.1"
            )
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            rewritten = config.read_text()
            self.assertIn("config-file-path=", rewritten)
            self.assertNotIn("config-file=/opt/nvidia", rewritten)
            self.assertIn(str(sample_root), rewritten)
            self.assertNotIn("/opt/nvidia/deepstream/deepstream", rewritten)
            self.assertEqual((project / "pipeline.txt.mainstream.bak").read_text(), original)
            self.assertIn('config = "pipeline.txt"', (project / "mainstream.toml").read_text())

    def test_yaml_is_diagnosed_but_never_rewritten(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp)
            config = project / "pipeline.yml"
            original = """source:
  location: file:///opt/nvidia/deepstream/deepstream/video.mp4
sink:
  sync: true
"""
            config.write_text(original)
            result = migrate(project, "--apply")
            self.assertIn(result.returncode, (0, 3), result.stderr)
            self.assertEqual(config.read_text(), original)
            report = json.loads(result.stdout)
            self.assertTrue(any(f["kind"] == "yaml-manual" for f in report["findings"]))

    def test_yaml_unsupported_sink_is_a_structured_blocker(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp)
            (project / "pipeline.yml").write_text("sink0:\n  enable: 1\n  type: 5\n")
            result = migrate(project)
            self.assertEqual(result.returncode, 3)
            report = json.loads(result.stdout)
            self.assertTrue(any(f["kind"] == "unsupported-sink" for f in report["findings"]))

    def test_source_only_project_gets_manual_entrypoint_finding(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            project = Path(tmp)
            source = project / "app.py"
            source.write_text("print('deepstream')\n")
            original = source.read_text()
            result = migrate(project, "--apply")
            self.assertEqual(result.returncode, 3)
            report = json.loads(result.stdout)
            self.assertTrue(any(f["kind"] == "entrypoint-manual" for f in report["findings"]))
            self.assertEqual(source.read_text(), original)
            self.assertFalse((project / "mainstream.toml").exists())


if __name__ == "__main__":
    unittest.main()
