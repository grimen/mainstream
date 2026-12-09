import json
import tempfile
import unittest
from pathlib import Path

from check_capture import check

ROOT = Path(__file__).resolve().parents[2] / "fixtures" / "infer_tensor_meta"


class ContractTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.capture = Path(self.tmp.name) / "capture.jsonl"
        self.stdout = Path(self.tmp.name) / "stdout.txt"
        self.stdout.write_text("End of stream\n")
        self.manifest = json.loads((ROOT / "manifest.json").read_text())
        self.events = json.loads((ROOT / "contract_capture.json").read_text())

    def verify(self):
        self.capture.write_text("\n".join(json.dumps(x) for x in self.events) + "\n")
        check(self.manifest, self.capture, self.stdout)

    def test_complete_contract(self):
        self.verify()

    def test_eos_without_tensors_fails(self):
        self.events = [e for e in self.events if e["kind"] != "tensor"]
        with self.assertRaises(AssertionError):
            self.verify()

    def test_missing_classifier_fails(self):
        self.events[-1]["labels"].pop("3")
        with self.assertRaises(AssertionError):
            self.verify()

    def test_missing_objects_fails(self):
        self.events[-1]["count"] = 0
        with self.assertRaises(AssertionError):
            self.verify()

    def test_wrong_dimensions_fail(self):
        self.events[0]["layers"][0]["dims"] = [4, 1, 1]
        with self.assertRaises(AssertionError):
            self.verify()
