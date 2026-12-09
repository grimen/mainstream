# SPDX-License-Identifier: Apache-2.0
import math
import unittest

from run_comparison import gpu_evidence, summarize


def rows(cell="n8_b8_tracker0", batch=8):
    result = []
    for run in range(1, 4):
        for kind, rate in (("provider", 1000), ("gpu", 960), ("cpu", 650)):
            result.append(
                dict(
                    cell=cell,
                    batch=batch,
                    run=run,
                    kind=kind,
                    rate=rate,
                    valid=True,
                    model_sha256="model",
                    failures=[],
                )
            )
    return result


class ComparisonTests(unittest.TestCase):
    def test_matched_useful_rates_and_spread(self):
        data = rows()
        data[1]["rate"] = 950
        data[4]["rate"] = 970
        result = summarize(data, "n8_b8_tracker0")
        self.assertEqual(result["gpu_range"], [950, 970])
        self.assertEqual(result["pipeline_provider_ratio"], 0.96)
        self.assertEqual(result["cpu_gpu_speedup"], 960 / 650)
        self.assertEqual(result["target_status"], "met")

    def test_n16_is_matched_to_effective_capacity_four(self):
        data = rows("n16_b16_tracker0", 4)
        self.assertEqual(summarize(data, "n16_b16_tracker0")["effective_batch"], 4)
        for row in data:
            if row["kind"] == "provider":
                row["batch"] = 16
        self.assertEqual(summarize(data, "n16_b16_tracker0")["target_status"], "incomplete")

    def test_missing_failed_duplicate_and_mixed_identity_cannot_pass(self):
        for mutation in ("missing", "failed", "duplicate", "identity", "nan"):
            data = rows()
            if mutation == "missing":
                data.pop(1)
            elif mutation == "failed":
                data[1]["valid"] = False
            elif mutation == "duplicate":
                data.append(data[1].copy())
            elif mutation == "identity":
                data[1]["model_sha256"] = "other"
            elif mutation == "nan":
                data[1]["rate"] = math.nan
            self.assertEqual(summarize(data, "n8_b8_tracker0")["target_status"], "incomplete")

    def test_residual_gap_is_reported_without_claiming_correctness_failure(self):
        data = rows()
        for row in data:
            if row["kind"] == "gpu":
                row["rate"] = 800
        result = summarize(data, "n8_b8_tracker0")
        self.assertEqual(result["target_status"], "residual_gap")
        self.assertAlmostEqual(result["gap_fraction"], 0.2)

    def test_gpu_path_requires_positive_coverage_and_no_fallbacks(self):
        self.assertTrue(gpu_evidence("")["failures"])
        self.assertFalse(
            gpu_evidence("mainstream-nvinfer-yolo-gpu: calls=10 samples=80 fallbacks=0")["failures"]
        )
        self.assertTrue(
            gpu_evidence("mainstream-nvinfer-yolo-gpu: calls=10 samples=80 fallbacks=1")["failures"]
        )


if __name__ == "__main__":
    unittest.main()
