# SPDX-License-Identifier: Apache-2.0
import copy
import unittest

from compare_e2e import direct_audit_errors, series_errors
from run_benchmark import CELLS


def manifest():
    return {
        "series": "msgconv-probe-v1",
        "model": "yolov8s.onnx",
        "measured_seconds": 300,
        "discard_seconds": 10,
        "warmup_seconds": 30,
        "environment": {"model_sha256": "model", "source_clip_sha256": "clip"},
        "cells": [
            {"cell": cell, "mode": mode} for cell in CELLS for mode in ("throughput", "latency")
        ],
    }


class ComparisonTests(unittest.TestCase):
    def test_sustained_direct_gates_require_audited_evidence(self):
        self.assertTrue(direct_audit_errors({"_series": {"audited_seconds": 299}}))
        self.assertTrue(direct_audit_errors({"_series": {"audited_seconds": 300}}))
        proof = {
            "_series": {
                "audited_seconds": 300,
                "source_results_sha256": {"amd": "a", "nvidia": "n"},
            },
            "_audit": {"amd": {"errors": []}, "nvidia": {"errors": []}},
        }
        self.assertEqual(direct_audit_errors(proof), [])
        proof["_audit"]["amd"]["errors"] = ["not_sustained"]
        self.assertTrue(direct_audit_errors(proof))

    def test_requires_exact_complete_matrix_and_same_model_series(self):
        amd, nvidia = manifest(), manifest()
        self.assertEqual(series_errors(amd, nvidia), [])
        for change in ("missing", "duplicate", "model", "hash", "duration", "warmup", "series"):
            bad = copy.deepcopy(nvidia)
            if change == "missing":
                bad["cells"].pop()
            if change == "duplicate":
                bad["cells"].append(bad["cells"][0])
            if change == "model":
                bad["model"] = "yolo11n.onnx"
            if change == "hash":
                bad["environment"]["model_sha256"] = "other"
            if change == "duration":
                bad["measured_seconds"] = 299
            if change == "warmup":
                bad["warmup_seconds"] = 0
            if change == "series":
                bad["series"] = "fakesink"
            with self.subTest(change=change):
                self.assertTrue(series_errors(amd, bad))


if __name__ == "__main__":
    unittest.main()
