#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Framework and DeepStream-version gates from the adoption design contract."""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
LAUNCHER = REPO / "mainstream"
sys.path.insert(0, str(REPO / "tools" / "mainstream_cli"))

from mainstream_cli.framework import compatibility, detect_project  # noqa: E402

SAVANT_YAML = """name: detector
parameters:
  batch_size: 1
pipeline:
  source:
    element: uridecodebin
    properties:
      uri: file:///tmp/person.mp4
  elements:
    - element: nvinfer@detector
      model:
        format: onnx
        model_file: yolo11n.onnx
  sink:
    - element: console_sink
"""


def cli(*args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [str(LAUNCHER), *args], capture_output=True, text=True, timeout=30, check=False
    )


class FrameworkDetectionTest(unittest.TestCase):
    def test_savant_schema_and_deepstream_base_are_detected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "module.yml").write_text(SAVANT_YAML)
            (root / "Dockerfile").write_text(
                "FROM nvcr.io/nvidia/deepstream:9.1-triton-multiarch\n"
            )
            detected = detect_project(root)
            self.assertEqual(detected.framework, "savant")
            self.assertEqual(detected.configs, [root / "module.yml"])
            self.assertEqual(detected.deepstream_version, "9.1")
            self.assertEqual(detected.confidence, "high")
            self.assertEqual(compatibility(detected), "supported")

    def test_deepstream_header_older_than_91_is_unsupported(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "pipeline.txt").write_text("[streammux]\nbatch-size=1\n")
            header = root / "nvds_version.h"
            header.write_text("#define NVDS_VERSION_MAJOR 9\n#define NVDS_VERSION_MINOR 0\n")
            detected = detect_project(root)
            self.assertEqual(detected.framework, "deepstream")
            self.assertEqual(detected.deepstream_version, "9.0")
            self.assertEqual(compatibility(detected), "unsupported")

    def test_newer_and_unknown_versions_are_unverified_not_supported(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "pipeline.txt").write_text("[streammux]\nbatch-size=1\n")
            self.assertEqual(compatibility(detect_project(root)), "unverified")
            (root / "Dockerfile").write_text("FROM nvcr.io/nvidia/deepstream:10.0-dev\n")
            self.assertEqual(compatibility(detect_project(root)), "unverified")

    def test_mixed_deepstream_and_savant_entrypoints_need_selection(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "module.yml").write_text(SAVANT_YAML)
            (root / "pipeline.txt").write_text("[streammux]\nbatch-size=1\n")
            detected = detect_project(root)
            self.assertEqual(detected.framework, "mixed")
            self.assertEqual(detected.confidence, "low")

    def test_explicit_version_override_is_recorded_as_user_evidence(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            detected = detect_project(Path(tmp), ds_version="9.1")
            self.assertEqual(detected.deepstream_version, "9.1")
            self.assertTrue(any("user override" in item for item in detected.evidence))

    def test_savant_apply_writes_manifest_without_changing_application(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            config = root / "module.yml"
            config.write_text(SAVANT_YAML)
            original = config.read_text()
            result = cli("--json", "migrate", str(root), "--apply", "--ds-version", "9.1")
            self.assertEqual(result.returncode, 3, result.stderr + result.stdout)
            report = json.loads(result.stdout)
            self.assertEqual(report["framework"], "savant")
            self.assertEqual(report["deepstream_version"], "9.1")
            self.assertTrue(any(f["kind"] == "savant-execution" for f in report["findings"]))
            self.assertEqual(config.read_text(), original)
            manifest = (root / "mainstream.toml").read_text()
            self.assertIn('framework = "savant"', manifest)
            self.assertIn('deepstream_version = "9.1"', manifest)

    def test_old_deepstream_apply_is_blocked_before_modification_or_build(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            config = root / "pipeline.txt"
            original = "[streammux]\nbatch-size=1\n"
            config.write_text(original)
            (root / "Dockerfile").write_text("FROM nvcr.io/nvidia/deepstream:9.0-samples\n")
            for args in (("migrate", str(root), "--apply"), ("run", str(root))):
                result = cli(*args)
                self.assertEqual(result.returncode, 3, result.stderr + result.stdout)
                self.assertIn("9.0", result.stderr + result.stdout)
            self.assertEqual(config.read_text(), original)
            self.assertFalse((root / "mainstream.toml").exists())

    def test_unknown_version_apply_needs_explicit_permission(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "pipeline.txt").write_text("[streammux]\nbatch-size=1\n")
            result = cli("migrate", str(root), "--apply")
            self.assertEqual(result.returncode, 3)
            self.assertFalse((root / "mainstream.toml").exists())

    def test_unverified_override_is_recorded_without_becoming_supported(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "pipeline.txt").write_text("[streammux]\nbatch-size=1\n")
            result = cli("--json", "migrate", str(root), "--apply", "--allow-unverified")
            self.assertEqual(result.returncode, 0, result.stderr + result.stdout)
            report = json.loads(result.stdout)
            self.assertEqual(report["compatibility"], "unverified")
            self.assertIn('compatibility = "unverified"', (root / "mainstream.toml").read_text())

    def test_conflicting_version_evidence_is_unverified(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "pipeline.txt").write_text("[streammux]\nbatch-size=1\n")
            (root / "Dockerfile").write_text("FROM nvcr.io/nvidia/deepstream:9.0-base\n")
            (root / "nvds_version.h").write_text(
                "#define NVDS_VERSION_MAJOR 9\n#define NVDS_VERSION_MINOR 1\n"
            )
            detected = detect_project(root)
            self.assertIsNone(detected.deepstream_version)
            self.assertEqual(compatibility(detected), "unverified")
            self.assertTrue(any("Conflicting" in item for item in detected.evidence))

    def test_savant_diagnosis_is_framework_aware(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "module.yml").write_text(SAVANT_YAML)
            (root / "Dockerfile").write_text("FROM nvcr.io/nvidia/deepstream:9.1-base\n")
            result = cli("--json", "diagnose", str(root))
            self.assertIn(result.returncode, (0, 1), result.stderr)
            report = json.loads(result.stdout)
            self.assertIn("checks", report, result.stdout + result.stderr)
            checks = {item["id"]: item for item in report["checks"]}
            self.assertEqual(checks["project.framework"]["status"], "pass")
            self.assertEqual(checks["project.deepstream-version"]["status"], "pass")
            self.assertEqual(checks["project.savant-execution"]["status"], "warn")
            self.assertNotIn("project.finding.0.yaml-manual", checks)

    def test_old_deepstream_diagnosis_is_a_failure(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "pipeline.txt").write_text("[streammux]\nbatch-size=1\n")
            (root / "Dockerfile").write_text("FROM nvcr.io/nvidia/deepstream:9.0-base\n")
            result = cli("--json", "diagnose", str(root))
            self.assertEqual(result.returncode, 1)
            report = json.loads(result.stdout)
            self.assertIn("checks", report, result.stdout + result.stderr)
            checks = {item["id"]: item for item in report["checks"]}
            self.assertEqual(checks["project.deepstream-version"]["status"], "fail")

    def test_savant_run_is_blocked_instead_of_using_deepstream_app(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "module.yml").write_text(SAVANT_YAML)
            result = cli("run", str(root), "--ds-version", "9.1")
            self.assertEqual(result.returncode, 3)
            self.assertIn("Savant execution", result.stderr)
            self.assertIn("savant.entrypoint", result.stderr)


if __name__ == "__main__":
    unittest.main()
