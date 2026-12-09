# SPDX-License-Identifier: Apache-2.0
import unittest

from stage_summary import stage_costs


class StageSummaryTests(unittest.TestCase):
    def test_costs_use_useful_samples_and_report_partial_slot_fill(self):
        text = (
            "mainstream-nvinfer-primary: batch=8 calls=10 samples=80 failures=0 preproc-us=800 preproc-wait-us=1600 provider-us=80000 metadata-us=8000 release-us=80\n"
            "mainstream-nvinfer-primary: batch=8 calls=6 samples=40 failures=0 preproc-us=400 preproc-wait-us=800 provider-us=40000 metadata-us=4000 release-us=40\n"
        )
        result = stage_costs(text, 8)
        self.assertEqual(result["executed_samples"], 120)
        self.assertEqual(result["contexts"], 2)
        self.assertEqual(result["inference_slot_fill"], 120 / 128)
        self.assertEqual(result["ms_per_sample"]["provider"], 1)
        self.assertEqual(result["ms_per_sample"]["metadata"], 0.1)
        self.assertEqual(result["ms_per_sample"]["preproc"], 0.01)

    def test_missing_failed_or_mismatched_counters_are_rejected(self):
        good = "mainstream-nvinfer-primary: batch=4 calls=1 samples=4 failures=0 preproc-us=1 preproc-wait-us=1 provider-us=100 metadata-us=1 release-us=1\n"
        for text, batch in (
            ("", 4),
            (good, 8),
            (good.replace("failures=0", "failures=1"), 4),
            (good.replace(" samples=4", " samples=0"), 4),
            (good.replace(" metadata-us=1", ""), 4),
        ):
            with self.assertRaises(ValueError):
                stage_costs(text, batch)


if __name__ == "__main__":
    unittest.main()
