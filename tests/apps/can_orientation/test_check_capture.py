import json
import tempfile
import unittest
from pathlib import Path

from check_capture import check

ROOT = Path(__file__).resolve().parents[2] / "fixtures" / "can_orientation"


class ContractTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.capture = Path(self.tmp.name) / "capture.jsonl"
        self.stdout = Path(self.tmp.name) / "stdout.txt"
        self.stdout.write_text("End of stream\n")
        self.manifest = json.loads((ROOT / "manifest.json").read_text())
        self.records = json.loads((ROOT / "contract_capture.json").read_text())

    def verify(self):
        self.capture.write_text("\n".join(json.dumps(x) for x in self.records) + "\n")
        check(self.manifest, self.capture, self.stdout)

    def test_complete_contract(self):
        self.verify()

    def test_eos_only_fails(self):
        self.records = []
        with self.assertRaises(AssertionError):
            self.verify()

    def test_missing_display_fails(self):
        self.records[0]["display_labels"] = []
        with self.assertRaises(AssertionError):
            self.verify()

    def test_nonfinite_angle_fails(self):
        self.records[1]["angle_deg"] = float("nan")
        with self.assertRaises(AssertionError):
            self.verify()

    def test_wrong_angle_fails(self):
        self.records[2]["angle_deg"] = 12.0
        with self.assertRaises(AssertionError):
            self.verify()

    def test_display_mismatch_fails(self):
        self.records[0]["display_labels"] = ["yaw: 77.000"]
        with self.assertRaises(AssertionError):
            self.verify()
