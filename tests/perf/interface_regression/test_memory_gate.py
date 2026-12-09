# SPDX-License-Identifier: Apache-2.0
import unittest

from memory_gate import assess_profile


def profile(heap, rss=None):
    return dict(
        cycles_per_epoch=2048,
        epochs=10,
        warmup_cycles=256,
        samples=[
            dict(cycles=i * 2048, heap_bytes=v, rss_bytes=(rss or [8_000_000] * 11)[i])
            for i, v in enumerate(heap)
        ],
    )


class MemoryGateTests(unittest.TestCase):
    def test_constant_footprint_and_bounded_allocator_retention_pass(self):
        self.assertEqual(assess_profile(profile([100_000] * 11))["status"], "pass")
        self.assertEqual(
            assess_profile(profile([100_000, 900_000] + [2_000_000] * 9))["status"], "pass"
        )

    def test_small_persistent_live_heap_leak_fails(self):
        result = assess_profile(profile([100_000 + i * 2048 * 8 for i in range(11)]))
        self.assertEqual(result["status"], "fail")
        self.assertIn("sustained_heap_growth", result["reasons"])

    def test_resident_growth_outside_malloc_is_detected(self):
        result = assess_profile(
            profile([100_000] * 11, [8_000_000 + i * 512_000 for i in range(11)])
        )
        self.assertEqual(result["status"], "fail")
        self.assertIn("sustained_resident_growth", result["reasons"])

    def test_late_single_allocation_is_not_labeled_unbounded_growth(self):
        self.assertEqual(assess_profile(profile([100_000] * 10 + [1_000_000]))["status"], "pass")

    def test_truncated_negative_nonfinite_or_wrong_cycle_evidence_is_invalid(self):
        bad = profile([100_000] * 11)
        bad["samples"].pop()
        self.assertEqual(assess_profile(bad)["status"], "invalid")
        for value in (-1, float("nan"), True):
            bad = profile([100_000] * 11)
            bad["samples"][5]["heap_bytes"] = value
            self.assertEqual(assess_profile(bad)["status"], "invalid")
        bad = profile([100_000] * 11)
        bad["samples"][5]["cycles"] = 1
        self.assertEqual(assess_profile(bad)["status"], "invalid")


class MemoryPairTests(unittest.TestCase):
    def test_candidate_growth_is_a_failure_but_reference_growth_invalidates_baseline(self):
        from memory_gate import assess_pair

        def row(status):
            return dict(
                assessment=dict(status=status), profile=dict(check_digest="0123456789abcdef")
            )

        self.assertEqual(
            assess_pair(dict(candidate=[row("fail")], reference=[row("pass")])), "fail"
        )
        self.assertEqual(
            assess_pair(dict(candidate=[row("pass")], reference=[row("fail")])), "invalid"
        )
        self.assertEqual(
            assess_pair(dict(candidate=[row("pass")], reference=[row("pass")])), "pass"
        )


class MemoryAuditTests(unittest.TestCase):
    def test_raw_log_and_summary_tampering_are_rejected(self):
        import hashlib
        import json
        import tempfile
        from pathlib import Path

        from memory_gate import audit_memory_report

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            logs = root / "memory"
            logs.mkdir()
            (root / "samples").mkdir()
            cpu = {}
            for variant in ("reference", "candidate"):
                path = root / "samples" / (variant + ".json")
                path.write_text("{}")
                cpu[variant] = hashlib.sha256(path.read_bytes()).hexdigest()
            observation = profile([100_000] * 11)
            observation["check_digest"] = "0123456789abcdef"
            pair = {}
            for variant in cpu:
                trials = []
                for trial in range(3):
                    log = logs / f"{variant}{trial}.log"
                    log.write_text("MEMORY_JSON " + json.dumps(observation) + "\n")
                    trials.append(
                        dict(
                            trial=trial,
                            log=log.name,
                            log_sha256=hashlib.sha256(log.read_bytes()).hexdigest(),
                            profile=observation,
                            assessment=assess_profile(observation),
                        )
                    )
                pair[variant] = trials
            report = dict(
                finished_unix=1,
                source_verified=True,
                controls=dict(repetitions=3),
                cpu_evidence=cpu,
                interfaces={"example::api": dict(status="pass", variants=pair)},
                unmeasured=[],
                status="pass",
            )
            path = logs / "REPORT.json"
            path.write_text(json.dumps(report))
            self.assertEqual(audit_memory_report(logs)["status"], "pass")
            original = path.read_text()
            report["interfaces"]["example::api"]["variants"]["candidate"][0]["assessment"] = {
                "status": "fail"
            }
            path.write_text(json.dumps(report))
            with self.assertRaisesRegex(ValueError, "decision differs"):
                audit_memory_report(logs)
            path.write_text(json.dumps(dict(report, finished_unix=None)))
            with self.assertRaisesRegex(ValueError, "unfinished"):
                audit_memory_report(logs)
            path.write_text(original)
            with (logs / "reference0.log").open("a") as changed:
                changed.write("altered raw profile")
            with self.assertRaisesRegex(ValueError, "log digest mismatch"):
                audit_memory_report(logs)
