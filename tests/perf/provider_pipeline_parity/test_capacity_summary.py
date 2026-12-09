# SPDX-License-Identifier: Apache-2.0
import unittest

from n16_capacity import capacity_summary


def rows():
    return [
        dict(
            kind=kind,
            run=run,
            rate=rate,
            valid=True,
            failures=[],
            model_sha256="model",
            capacity=8,
            sources=16 if kind == "pipeline" else None,
            mux_batch=16 if kind == "pipeline" else None,
            seconds=300,
        )
        for run in (1, 2, 3)
        for kind, rate in (("pipeline", 1100), ("provider", 1450))
    ]


class CapacitySummaryTests(unittest.TestCase):
    def test_explicit_capacity_matches_provider_instead_of_cell_name(self):
        result = capacity_summary(rows())
        self.assertEqual(result["status"], "complete")
        self.assertEqual(result["inference_capacity"], 8)
        self.assertEqual(result["mux_batch"], 16)
        self.assertEqual(result["pipeline_provider_ratio"], 1100 / 1450)

    def test_missing_duplicate_wrong_capacity_or_mixed_model_cannot_pass(self):
        for mutation in (
            "missing",
            "duplicate",
            "capacity",
            "identity",
            "missing_hash",
            "duration",
            "failed",
        ):
            data = rows()
            if mutation == "missing":
                data.pop()
            elif mutation == "duplicate":
                data[2]["run"] = 1
            elif mutation == "capacity":
                data[0]["capacity"] = 4
            elif mutation == "identity":
                data[0]["model_sha256"] = "other"
            elif mutation == "missing_hash":
                for row in data:
                    row.pop("model_sha256")
            elif mutation == "duration":
                data[0]["seconds"] = 20
            elif mutation == "failed":
                data[0]["valid"] = False
            self.assertEqual(capacity_summary(data)["status"], "incomplete")


if __name__ == "__main__":
    unittest.main()
