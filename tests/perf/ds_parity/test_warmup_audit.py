# SPDX-License-Identifier: Apache-2.0
import hashlib
import tempfile
import unittest
from pathlib import Path

from compare_results import audit_warmup

CELL = "n4_b4_tracker0"


def perf_log(seconds=30, sources=4, extra=""):
    row = "**PERF:  " + "\t".join("30.01 (30.00)" for _ in range(sources)) + "\n"
    return extra + row * seconds + "** INFO: <bus_callback:291>: Received EOS\nApp run successful\n"


class WarmupAuditTests(unittest.TestCase):
    def cell(self, root, text=None, recorded=True, returncode=0):
        directory = root / "amd" / CELL
        directory.mkdir(parents=True)
        entry = {"cell": CELL, "sources": 4, "warmup": {"returncode": returncode}}
        if text is not None:
            (directory / "run0.log").write_text(text)
            if recorded:
                entry["warmup"]["log_sha256"] = hashlib.sha256(text.encode()).hexdigest()
        return entry

    def failures(self, **arguments):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            return audit_warmup(root, "amd", self.cell(root, **arguments), 30)["failures"]

    def test_clean_hashed_warmup_passes(self):
        self.assertEqual(self.failures(text=perf_log()), [])

    def test_clean_exit_does_not_hide_a_bad_warmup(self):
        for name, extra in (
            ("fp32_fallback", "FP16 compile failed; retrying FP32\n"),
            ("pipeline_error", "ERROR from element primary_gie: Failed to parse bboxes\n"),
            ("dummy_passthrough", "nvinfer: dummy passthrough\n"),
        ):
            with self.subTest(name=name):
                self.assertIn(name, self.failures(text=perf_log(extra=extra)))
        truncated = perf_log().replace("App run successful\n", "")
        self.assertIn("unsuccessful_exit", self.failures(text=truncated))
        self.assertIn("no_stable_perf_samples", self.failures(text="App run successful\n"))

    def test_warmup_log_must_exist_and_match_its_recorded_digest(self):
        self.assertIn("missing_log", self.failures())
        self.assertIn("log_hash_unrecorded", self.failures(text=perf_log(), recorded=False))
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            entry = self.cell(root, text=perf_log())
            (root / "amd" / CELL / "run0.log").write_text(perf_log(seconds=31))
            self.assertIn("log_hash_mismatch", audit_warmup(root, "amd", entry, 30)["failures"])

    def test_failed_or_absent_warmup_is_reported(self):
        self.assertIn("nonzero_exit", self.failures(text=perf_log(), returncode=1))
        with tempfile.TemporaryDirectory() as directory:
            entry = {"cell": CELL, "sources": 4, "warmup": None}
            self.assertEqual(
                audit_warmup(Path(directory), "amd", entry, 30)["failures"], ["missing_warmup"]
            )


if __name__ == "__main__":
    unittest.main()
