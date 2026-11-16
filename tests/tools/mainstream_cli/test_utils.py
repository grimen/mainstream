#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

from __future__ import annotations

import sys
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools" / "mainstream_cli"))

from mainstream_cli.util import redact_text  # noqa: E402


class RedactionContractTest(unittest.TestCase):
    def test_redacts_uri_credentials_and_sensitive_query_values(self) -> None:
        value = redact_text(
            "rtsp://alice:secret@camera.example/live?token=abc123&transport=tcp "
            "https://example.test/model?api_key=xyz"
        )
        self.assertNotIn("alice", value)
        self.assertNotIn("secret", value)
        self.assertNotIn("abc123", value)
        self.assertNotIn("xyz", value)
        self.assertIn("transport=tcp", value)
        self.assertIn("<redacted>", value)

    def test_redacts_home_paths_without_hiding_project_names(self) -> None:
        value = redact_text("/home/alice/projects/demo", home=Path("/home/alice"))
        self.assertEqual(value, "~/projects/demo")


if __name__ == "__main__":
    unittest.main()
