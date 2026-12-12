# SPDX-License-Identifier: Apache-2.0
import unittest

from allocation_report import summarize


def sample(t, entries=None, live=1, units=3110400):
    row = {
        "pid": 42,
        "monotonic_us": t,
        "final": False,
        "overflows": 0,
        "untracked_releases": 0,
        "resolution_failures": 0,
        "counts": {"hip_device": {"live": live, "units": units}},
    }
    if entries is not None:
        row.update(
            device_allocations=entries,
            process_maps_complete=True,
            process_maps=["1000-2000 r-xp 00001000 00:01 1 /tmp/converter.so\n"],
        )
    return row


class AllocationReportTests(unittest.TestCase):
    def test_old_counters_do_not_prove_allocation_size_or_owner(self):
        report = summarize([sample(0), sample(1000000, live=2, units=6220800)], 42, 0, 2000000)
        self.assertEqual(report["live_delta"], 1)
        self.assertEqual(report["bytes_delta"], 3110400)
        self.assertEqual(report["bytes_per_net_allocation"], 3110400)
        self.assertEqual(report["attribution"], "unmeasured")
        self.assertNotIn("sites", report)

    def test_address_relocation_and_live_conservation(self):
        frame = {"address": "0xabc", "bytes": 3110400, "stack": ["0x1100"]}
        tensor = {"address": "0xdef", "bytes": 4096, "stack": ["0x1200"]}
        report = summarize(
            [sample(0, [frame]), sample(1000000, [frame, tensor], live=2, units=3114496)],
            42,
            0,
            2000000,
        )
        self.assertEqual(report["attribution"], "measured")
        sites = report["sites"]
        self.assertEqual(len(sites), 2)
        self.assertEqual(sites[0]["stack"], [{"module": "/tmp/converter.so", "offset": "0x1100"}])
        self.assertEqual(sites[1]["live_delta"], 1)
        self.assertEqual(sites[1]["bytes_delta"], 4096)

    def test_incomplete_or_inconsistent_evidence_is_rejected(self):
        for rows in (
            [sample(0), sample(0)],
            [sample(0), sample(1000000) | {"pid": 99}],
            [sample(0) | {"overflows": 1}],
            [sample(0), sample(5000000)],
        ):
            with self.subTest(rows=rows), self.assertRaises(ValueError):
                summarize(rows, 42, 0, 2000000)

    def test_incomplete_allocation_detail_is_rejected_with_full_time_coverage(self):
        rows = [sample(0, [], live=1), sample(1000000, [], live=1)]
        with self.assertRaisesRegex(ValueError, "does not match"):
            summarize(rows, 42, 0, 2000000)
        rows = [sample(0, [], live=0, units=0), sample(1000000, live=0, units=0)]
        with self.assertRaisesRegex(ValueError, "missing from some"):
            summarize(rows, 42, 0, 2000000)
        frame = {"address": "0xabc", "bytes": 3110400, "stack": ["0x1100"]}
        rows = [sample(t, [frame, frame], live=2, units=6220800) for t in (0, 1000000)]
        with self.assertRaisesRegex(ValueError, "duplicate live"):
            summarize(rows, 42, 0, 2000000)

    def test_unmapped_stack_is_not_attributed_to_a_component(self):
        frame = {"address": "0xabc", "bytes": 3110400, "stack": ["0x9000"]}
        report = summarize([sample(0, [frame]), sample(1000000, [frame])], 42, 0, 2000000)
        self.assertEqual(report["attribution"], "partial")
        self.assertIsNone(report["sites"][0]["stack"][0]["module"])

    def test_transient_peak_is_retained_even_when_endpoints_match(self):
        frames = [
            {"address": hex(0xABC + i), "bytes": 3110400, "stack": ["0x1100"]} for i in range(3)
        ]
        rows = [
            sample(0, frames[:1]),
            sample(1000000, frames, live=3, units=9331200),
            sample(2000000, frames[:1]),
        ]
        report = summarize(rows, 42, 0, 3000000)
        self.assertEqual(report["live_delta"], 0)
        self.assertEqual(report["live_peak"], 3)
        self.assertEqual(report["bytes_peak"], 9331200)
        self.assertEqual(report["sites"][0]["live_peak"], 3)
        self.assertEqual(report["sites"][0]["live_delta"], 0)

    def test_owner_present_only_between_endpoints_is_not_omitted(self):
        transient = {"address": "0xabc", "bytes": 4096, "stack": ["0x1200"]}
        rows = [
            sample(0, [], live=0, units=0),
            sample(1000000, [transient], live=1, units=4096),
            sample(2000000, [], live=0, units=0),
        ]
        report = summarize(rows, 42, 0, 3000000)
        self.assertEqual(len(report["sites"]), 1)
        self.assertEqual(report["sites"][0]["live_peak"], 1)
        self.assertEqual(report["sites"][0]["live_delta"], 0)

    def test_inflight_release_allows_reused_address_but_not_duplicate_generation(self):
        old = {
            "address": "0xabc",
            "bytes": 3110400,
            "stack": ["0x1100"],
            "allocation_id": 1,
            "state": "releasing",
        }
        new = {
            "address": "0xabc",
            "bytes": 4096,
            "stack": ["0x1200"],
            "allocation_id": 2,
            "state": "active",
        }
        rows = [sample(t, [old, new], live=2, units=3114496) for t in (0, 1000000)]
        report = summarize(rows, 42, 0, 2000000)
        self.assertEqual(report["attribution"], "measured")
        self.assertEqual(len(report["sites"]), 2)
        for invalid in (
            old | {"allocation_id": 2},
            old | {"state": "active"},
            old | {"state": "unknown"},
        ):
            rows = [sample(t, [invalid, new], live=2, units=3114496) for t in (0, 1000000)]
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                summarize(rows, 42, 0, 2000000)


if __name__ == "__main__":
    unittest.main()
