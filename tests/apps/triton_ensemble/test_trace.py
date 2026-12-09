"""Contract tests derived from the public ensemble config and backend source."""

import copy
import unittest

from validate_trace import validate_capture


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
        {"requests": [result(0, 2)]},
        {"requests": [result(1, 2)]},
        {"requests": [result(2, 2)]},
        {"requests": [result(3, 2)]},
    ],
    "eos": True,
}


class TraceContract(unittest.TestCase):
    def test_accepts_independent_stream_counts_and_labels(self):
        validate_capture(GOOD)

    def test_rejects_eos_only(self):
        bad = copy.deepcopy(GOOD)
        bad["batches"] = []
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_single_model_substitute(self):
        bad = copy.deepcopy(GOOD)
        bad["origin"] = "onnxruntime:single-model"
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_cross_stream_count(self):
        bad = copy.deepcopy(GOOD)
        bad["batches"][1]["requests"][0]["count"] = 3
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_missing_classifier_label(self):
        bad = copy.deepcopy(GOOD)
        bad["batches"][0]["requests"][0]["vehicle_make"] = ""
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_unqualified_classifier_score(self):
        bad = copy.deepcopy(GOOD)
        bad["batches"][0]["requests"][0]["vehicle_make_score"] = 0.1
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_rejects_missing_configured_stream(self):
        bad = copy.deepcopy(GOOD)
        bad["batches"][0]["requests"].pop()
        bad["batches"].pop()
        with self.assertRaises(ValueError):
            validate_capture(bad, expected_stream_ids=[0, 1, 2, 3])

    def test_rejects_unconfigured_stream(self):
        bad = copy.deepcopy(GOOD)
        bad["batches"][0]["requests"][3]["stream_id"] = 4
        bad["batches"][4]["requests"][0]["stream_id"] = 4
        with self.assertRaises(ValueError):
            validate_capture(bad, expected_stream_ids=[0, 1, 2, 3])

    def test_requires_manifest_min_distinct_counts(self):
        with self.assertRaises(ValueError):
            validate_capture(GOOD, min_distinct_counts=3)

    def test_rejects_tolerance_below_source_threshold(self):
        bad = copy.deepcopy(GOOD)
        bad["batches"][0]["requests"][0]["vehicle_make_score"] = 0.50
        with self.assertRaises(ValueError):
            validate_capture(bad, score_tolerance=0.02)

    def test_rejects_missing_eos(self):
        bad = copy.deepcopy(GOOD)
        bad["eos"] = False
        with self.assertRaises(ValueError):
            validate_capture(bad)

    def test_same_stream_batch_shares_end_count(self):
        bad = copy.deepcopy(GOOD)
        bad["batches"][1]["requests"] *= 2
        bad["batches"][1]["requests"][0]["count"] = 3
        bad["batches"][1]["requests"][1]["count"] = 3
        bad["batches"][2]["requests"][0]["count"] = 2
        validate_capture(bad)


if __name__ == "__main__":
    unittest.main()
