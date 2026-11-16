#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools" / "mainstream_cli"))

from mainstream_cli.cli import _modified_config  # noqa: E402
from mainstream_cli.project import Project  # noqa: E402


class RunConfigContractTest(unittest.TestCase):
    def test_yaml_headless_changes_sink_not_source(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            config = root / "pipeline.yml"
            original = """source0:
  enable: 1
  type: 2
  uri: file:///tmp/demo.mp4
sink0:
  enable: 1
  type: 2
  sync: true
"""
            config.write_text(original)
            project = Project(root, config, "external", "demo")
            temporary = _modified_config(project, None, True)
            self.assertIsNotNone(temporary)
            try:
                result = temporary.read_text()
                self.assertIn("type: 2\n  uri:", result)
                self.assertIn("type: 1\n  sync: false", result)
                self.assertEqual(config.read_text(), original)
            finally:
                temporary.unlink()


if __name__ == "__main__":
    unittest.main()
