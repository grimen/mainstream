# SPDX-License-Identifier: Apache-2.0
"""Acceptance must use evidence for the source currently being reviewed."""

import hashlib
import tempfile
import unittest
from pathlib import Path

from evidence import verify_source_snapshot


class SourceTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.source = self.root / "tests/perf/interface_regression/work.c"
        self.source.parent.mkdir(parents=True)
        self.source.write_text("original source")
        self.record = {
            "workloads": {"work.c": hashlib.sha256(self.source.read_bytes()).hexdigest()}
        }

    def test_exact_source_snapshot_is_accepted(self):
        verify_source_snapshot(self.record, self.root)

    def test_old_evidence_cannot_accept_changed_source(self):
        self.source.write_text("changed source")
        with self.assertRaisesRegex(ValueError, "source changed"):
            verify_source_snapshot(self.record, self.root)

    def test_paths_cannot_escape_repository(self):
        self.record["workloads"] = {"../outside.c": "a" * 64}
        with self.assertRaisesRegex(ValueError, "unsafe source path"):
            verify_source_snapshot(self.record, self.root)


if __name__ == "__main__":
    unittest.main()
