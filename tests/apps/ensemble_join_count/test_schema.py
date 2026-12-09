"""Feed the Triton ensemble capture oracle. These cases are not a second join."""

from __future__ import annotations

import copy
import sys
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "triton_ensemble"))
from validate_trace import validate_capture  # noqa: E402


def result(stream_id, count):
    return {
        "stream_id": stream_id,
        "count": count,
        "vehicle_make": "ford",
        "vehicle_type": "coupe",
        "vehicle_make_score": 0.8,
        "vehicle_type_score": 0.8,
    }


GOOD = {
    "origin": "deepstream-app:TritonBackendEnsemble",
    "batches": [
        {"requests": [result(0, 1), result(1, 1), result(2, 1), result(3, 1)]},
        {"requests": [result(3, 2), result(1, 2), result(0, 2), result(2, 2)]},
    ],
    "eos": True,
}


class SchemaContract(unittest.TestCase):
    def test_good_joined_sequence(self):
        validate_capture(GOOD)

    def test_reordered_batch_still_advances_each_stream(self):
        capture = copy.deepcopy(GOOD)
        capture["batches"][1]["requests"] = [
            result(2, 2),
            result(0, 2),
            result(3, 2),
            result(1, 2),
        ]
        validate_capture(capture)

    def test_cross_stream_count_rejected(self):
        capture = copy.deepcopy(GOOD)
        capture["batches"][1]["requests"][0]["count"] = 9
        with self.assertRaises(ValueError):
            validate_capture(capture)

    def test_non_advancing_count_rejected(self):
        capture = copy.deepcopy(GOOD)
        capture["batches"][1]["requests"][0]["count"] = 1
        with self.assertRaises(ValueError):
            validate_capture(capture)

    def test_absent_label_rejected(self):
        capture = copy.deepcopy(GOOD)
        capture["batches"][0]["requests"][2]["vehicle_type"] = " "
        with self.assertRaises(ValueError):
            validate_capture(capture)

    def test_absent_eos_rejected(self):
        capture = copy.deepcopy(GOOD)
        capture["eos"] = False
        with self.assertRaises(ValueError):
            validate_capture(capture)

    def test_malformed_origin_rejected(self):
        capture = copy.deepcopy(GOOD)
        capture["origin"] = "onnxruntime:single-model"
        with self.assertRaises(ValueError):
            validate_capture(capture)

    def test_missing_stream_rejected(self):
        capture = copy.deepcopy(GOOD)
        capture["batches"][0]["requests"] = capture["batches"][0]["requests"][:3]
        capture["batches"][1]["requests"] = [
            result(0, 2),
            result(1, 2),
            result(2, 2),
        ]
        with self.assertRaises(ValueError):
            validate_capture(capture)


if __name__ == "__main__":
    unittest.main()
