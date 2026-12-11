# SPDX-License-Identifier: Apache-2.0
import unittest

from gate import classify, compare, describe, no_reference_interfaces, required_interfaces


class GateTests(unittest.TestCase):
    def test_requested_threshold_boundaries(self):
        for value, expected in [
            (100, "pass"),
            (104.999, "pass"),
            (105, "warn"),
            (109.999, "warn"),
            (110, "fail"),
            (150, "fail"),
        ]:
            with self.subTest(value=value):
                self.assertEqual(classify(100, value), expected)

    def test_thresholds_remain_exact_for_small_and_large_units(self):
        self.assertEqual(classify(1e308, 1e308), "pass")
        self.assertEqual(classify(0.1, 0.11), "fail")
        self.assertEqual(classify(0.1, 0.105), "warn")

    def test_invalid_measurements_never_pass(self):
        for value in [0, -1, True, False, float("nan"), float("inf")]:
            with self.assertRaises(ValueError):
                classify(100, value)
            with self.assertRaises(ValueError):
                classify(value, 100)

    def test_missing_and_mismatched_evidence_is_incomplete(self):
        base = dict(
            schema=1,
            host={"cpu": "test"},
            controls={"mode": "cpu"},
            workloads={"case": "hash"},
            interfaces={},
        )
        self.assertEqual(compare(base, base, {"lib::fn"})["status"], "incomplete")
        other = dict(base, host={"cpu": "different"})
        with self.assertRaises(ValueError):
            compare(base, other, {"lib::fn"})

    def test_each_interface_is_gated_independently(self):
        row = dict(valid=True, repetitions=11, calls=100, mean_ns=100)
        base = dict(
            schema=1,
            host={"cpu": "test"},
            controls={"mode": "cpu"},
            workloads={"case": "hash"},
            interfaces={"a": row, "b": row},
        )
        candidate = dict(
            base, interfaces={"a": dict(row, mean_ns=105), "b": dict(row, mean_ns=110)}
        )
        result = compare(base, candidate, {"a", "b"})
        self.assertEqual(result["status"], "fail")
        self.assertEqual([r["status"] for r in result["interfaces"]], ["warn", "fail"])

    def _pair(self, reference, candidate):
        base = dict(
            schema=1,
            host={"cpu": "test"},
            controls={"mode": "cpu"},
            workloads={"case": "hash"},
            interfaces={"a": reference},
        )
        return base, dict(base, interfaces={"a": candidate})

    def test_output_difference_is_reported_and_never_decides(self):
        # NVIDIA output is not a correctness oracle: a different digest is
        # reported, and the decision comes from timing alone.
        good = dict(
            valid=True,
            repetitions=11,
            calls=2560,
            mean_ns=100,
            samples=[{"check_digest": "nvidia"}],
        )
        for mean, expected in ((100, "pass"), (106, "warn"), (110, "fail")):
            with self.subTest(mean=mean):
                base, candidate = self._pair(
                    good, dict(good, mean_ns=mean, samples=[{"check_digest": "other"}])
                )
                result = compare(base, candidate, {"a"})
                row = result["interfaces"][0]
                self.assertEqual(row["status"], expected)
                self.assertEqual(result["status"], expected)
                self.assertEqual(row["output_difference"], "differs")
                self.assertEqual(result["output_differences"], ["a"])

    def test_varying_output_is_reported_and_never_decides(self):
        good = dict(valid=True, repetitions=11, calls=2560, mean_ns=100)
        base, candidate = self._pair(
            dict(good, samples=[{"check_digest": "x"}]),
            dict(good, samples=[{"check_digest": "x"}, {"check_digest": "y"}]),
        )
        result = compare(base, candidate, {"a"})
        self.assertEqual(result["status"], "pass")
        self.assertEqual(result["interfaces"][0]["output_difference"], "varies between repetitions")

    def test_equal_or_absent_digests_are_not_reported_as_differences(self):
        good = dict(valid=True, repetitions=11, calls=2560, mean_ns=100)
        for samples, expected in (
            ([{"check_digest": "x"}], "same"),
            ([{}], "not compared"),
        ):
            with self.subTest(expected=expected):
                base, candidate = self._pair(
                    dict(good, samples=samples), dict(good, samples=samples)
                )
                result = compare(base, candidate, {"a"})
                self.assertEqual(result["interfaces"][0]["output_difference"], expected)
                self.assertEqual(result["output_differences"], [])

    def test_serial_clock_calibration_cannot_hide_a_failure(self):
        row = dict(
            valid=True,
            repetitions=11,
            calls=2560,
            mean_ns=100,
            samples=[dict(serial=True, timer_overhead_ns=12)],
        )
        base = dict(
            schema=1,
            host={"cpu": "test"},
            controls={"cpu_warmup_ns": 250000000},
            workloads={"case": "hash"},
            interfaces={"a": row},
        )
        candidate = dict(base, interfaces={"a": dict(row, mean_ns=120)})
        self.assertEqual(compare(base, candidate, {"a"})["interfaces"][0]["status"], "fail")
        # Within 10% the calibrations are comparable and timing decides.
        candidate["interfaces"]["a"]["samples"] = [dict(serial=True, timer_overhead_ns=13)]
        self.assertEqual(compare(base, candidate, {"a"})["interfaces"][0]["status"], "fail")
        candidate["interfaces"]["a"]["samples"] = [dict(serial=True, timer_overhead_ns=24)]
        self.assertEqual(compare(base, candidate, {"a"})["interfaces"][0]["status"], "invalid")
        candidate["interfaces"]["a"]["samples"] = [dict(serial=True)]
        self.assertEqual(compare(base, candidate, {"a"})["interfaces"][0]["status"], "invalid")
        # A missing calibration on the reference side is just as invalid.
        candidate["interfaces"]["a"]["samples"] = [dict(serial=True, timer_overhead_ns=12)]
        reference = dict(base, interfaces={"a": dict(row, samples=[dict(serial=True)])})
        self.assertEqual(compare(reference, candidate, {"a"})["interfaces"][0]["status"], "invalid")

    def test_missing_measurement_is_unmeasured_whatever_any_export_map_says(self):
        # Required-ness comes from the public-header inventory; no NVIDIA
        # export table decides whether a missing candidate measurement fails.
        base = dict(
            schema=1,
            host={"cpu": "test"},
            controls={"mode": "cpu"},
            workloads={"case": "hash"},
            interfaces={},
            availability={"a": {"present": True}},
        )
        other = dict(base, availability={"a": {"present": False}})
        result = compare(base, other, {"a"})
        self.assertEqual(result["status"], "incomplete")
        self.assertEqual(result["interfaces"][0]["status"], "unmeasured")
        self.assertNotIn("candidate_mean_ns", result["interfaces"][0])

    def test_noise_is_reported_with_the_decision_and_does_not_change_it(self):
        good = dict(valid=True, repetitions=11, calls=2560, mean_ns=100)
        base, candidate = self._pair(
            dict(good, coefficient_of_variation=0.2),
            dict(good, mean_ns=110, coefficient_of_variation=0.01),
        )
        result = compare(base, candidate, {"a"})
        row = result["interfaces"][0]
        self.assertEqual(row["status"], "fail")
        self.assertTrue(row["noisy"])
        self.assertEqual(result["noisy_decisions"], ["a"])
        self.assertIn("noisy", describe(row))
        quiet = dict(row, noisy=False)
        self.assertNotIn("noisy", describe(quiet))

    def test_candidate_correctness_failure_is_fatal(self):
        good = dict(valid=True, repetitions=11, calls=2560, mean_ns=100)
        base = dict(
            schema=1,
            host={"cpu": "test"},
            controls={"mode": "cpu"},
            workloads={"case": "hash"},
            interfaces={"a": good},
        )
        candidate = dict(
            base, interfaces={"a": dict(good, valid=False, errors=["missing nested labels"])}
        )
        result = compare(base, candidate, {"a"})
        self.assertEqual(result["status"], "fail")
        self.assertFalse(result["coverage_complete"])
        self.assertEqual(result["interfaces"][0]["status"], "error")

    def test_invalid_reference_is_not_a_fast_baseline(self):
        good = dict(valid=True, repetitions=11, calls=100, mean_ns=100)
        base = dict(
            schema=1,
            host={"cpu": "test"},
            controls={"mode": "cpu"},
            workloads={"case": "hash"},
            interfaces={"a": dict(good, valid=False, mean_ns=None, errors=["SIGSEGV"])},
        )
        candidate = dict(base, interfaces={"a": good})
        result = compare(base, candidate, {"a"})
        self.assertEqual(result["status"], "incomplete")
        self.assertEqual(result["interfaces"][0]["status"], "invalid")


class SelectionTests(unittest.TestCase):
    inventory = dict(
        interfaces=[
            dict(id="meta::copy", scope="cpu"),
            dict(id="meta::acquire", scope="cpu"),
            dict(id="surface::map", scope="gpu"),
            dict(id="meta::roi", scope="no_reference", reason="reference crashes"),
        ]
    )

    def test_no_reference_interfaces_are_not_required_and_stay_listed(self):
        self.assertNotIn("meta::roi", required_interfaces(self.inventory, []))
        self.assertEqual(
            no_reference_interfaces(self.inventory),
            [dict(interface="meta::roi", reason="reference crashes")],
        )
        with self.assertRaisesRegex(ValueError, "not a CPU"):
            required_interfaces(self.inventory, ["meta::roi"])

    def test_default_requires_every_cpu_interface(self):
        self.assertEqual(required_interfaces(self.inventory, []), {"meta::copy", "meta::acquire"})

    def test_focused_selection_requires_only_named_interfaces(self):
        self.assertEqual(required_interfaces(self.inventory, ["meta::copy"]), {"meta::copy"})

    def test_selection_outside_cpu_inventory_is_rejected(self):
        for wrong in (["meta::meta::copy"], ["surface::map"]):
            with self.subTest(wrong=wrong), self.assertRaisesRegex(ValueError, "not a CPU"):
                required_interfaces(self.inventory, wrong)


if __name__ == "__main__":
    unittest.main()
