# SPDX-License-Identifier: Apache-2.0
"""Evidence contracts: timings must be bound to the reference and parsed logs."""

import hashlib
import json
import tempfile
import unittest
from pathlib import Path

from evidence import audit_record


class EvidenceTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        raw = dict(
            symbol="fn", operations=256, elapsed_ns=25600, valid=True, module="/sdk/lib/libcpu.so"
        )
        samples = []
        for i in range(11):
            log = self.root / f"run{i}.log"
            log.write_text("BENCHMARK_JSON " + json.dumps(raw) + "\nSTDERR\n")
            samples.append(
                dict(raw, log=log.name, log_sha256=hashlib.sha256(log.read_bytes()).hexdigest())
            )
        self.record = dict(
            schema=1,
            host={"cpu": "test"},
            workloads={"cpu.c": "a" * 64},
            controls=dict(
                batch=256,
                repetitions=11,
                warmups=3,
                instrumentation="off",
                image="sha256:" + "b" * 64,
                clients={"client": "c" * 64},
            ),
            provenance=dict(
                implementation="NVIDIA DeepStream 9.1",
                module_root="/sdk/lib",
                libraries={"cpu": "d" * 64},
            ),
            finished_unix=1,
            interfaces={
                "cpu::fn": dict(
                    valid=True, errors=[], repetitions=11, calls=2816, mean_ns=100, samples=samples
                )
            },
        )

        attempts = [
            dict(log=sample["log"], log_sha256=sample["log_sha256"], run=i, returncode=0)
            for i, sample in enumerate(samples)
        ]
        for i in range(-3, 0):
            log = self.root / f"warm{i}.log"
            log.write_text("BENCHMARK_JSON " + json.dumps(raw) + "\nSTDERR\n")
            attempts.append(
                dict(
                    log=log.name,
                    log_sha256=hashlib.sha256(log.read_bytes()).hexdigest(),
                    run=i,
                    returncode=0,
                )
            )
        self.record["interfaces"]["cpu::fn"]["attempts"] = attempts

    def audit(self):
        path = self.root / "reference.json"
        path.write_text(json.dumps(self.record))
        return audit_record(path, "NVIDIA DeepStream 9.1")

    def test_claimed_cpu_warmup_requires_raw_calibration(self):
        self.record["controls"]["cpu_warmup_ns"] = 250000000
        path = self.root / "record.json"
        path.write_text(json.dumps(self.record))
        with self.assertRaisesRegex(ValueError, "CPU warm-up/calibration"):
            audit_record(path, "NVIDIA DeepStream 9.1")

    def test_undeclared_operation_multipliers_are_rejected(self):
        self.record["controls"]["operation_repeats"] = {"cpu::fn": 256}
        with self.assertRaisesRegex(ValueError, "repeat controls"):
            self.audit()

    def test_longer_observations_require_complete_raw_attempt_coverage(self):
        from sampling import LONG_OBSERVATIONS

        self.record["controls"]["observation_repetitions"] = LONG_OBSERVATIONS
        self.record["interfaces"]["nvds_meta::nvds_remove_display_meta_from_frame"] = self.record[
            "interfaces"
        ].pop("cpu::fn")
        with self.assertRaisesRegex(ValueError, "attempt coverage"):
            self.audit()

    def test_declared_long_collection_is_accepted_when_all_logs_are_present(self):
        from sampling import LONG_OBSERVATIONS

        identity = "nvds_meta::nvds_remove_display_meta_from_frame"
        self.record["controls"]["observation_repetitions"] = LONG_OBSERVATIONS
        samples, attempts = [], []
        for run in range(-3, 201):
            raw = dict(
                symbol=identity.split("::")[1],
                operations=256,
                elapsed_ns=25600,
                valid=True,
                module="/sdk/lib/libcpu.so",
            )
            log = self.root / f"long-{run}.log"
            log.write_text("BENCHMARK_JSON " + json.dumps(raw) + "\nSTDERR\n")
            hashed = hashlib.sha256(log.read_bytes()).hexdigest()
            attempts.append(dict(run=run, returncode=0, log=log.name, log_sha256=hashed))
            if run >= 0:
                samples.append(dict(raw, log=log.name, log_sha256=hashed))
        self.record["interfaces"] = {
            identity: dict(
                valid=True,
                errors=[],
                repetitions=201,
                calls=201 * 256,
                mean_ns=100,
                samples=samples,
                attempts=attempts,
            )
        }
        self.assertEqual(self.audit()["interfaces"][identity]["repetitions"], 201)

    def test_valid_matched_raw_observations(self):
        self.assertEqual(self.audit()["interfaces"]["cpu::fn"]["mean_ns"], 100)

    def test_another_implementation_cannot_be_the_reference(self):
        self.record["provenance"]["implementation"] = "MainStream"
        with self.assertRaisesRegex(ValueError, "implementation"):
            self.audit()

    def test_modified_log_and_relabelled_timing_are_rejected(self):
        (self.root / "run0.log").write_text("replacement")
        with self.assertRaisesRegex(ValueError, "log digest"):
            self.audit()

    def test_summary_cannot_override_raw_average(self):
        self.record["interfaces"]["cpu::fn"]["mean_ns"] = 1
        with self.assertRaisesRegex(ValueError, "mean"):
            self.audit()

    def test_recorded_samples_must_match_log(self):
        self.record["interfaces"]["cpu::fn"]["samples"][0]["elapsed_ns"] = 1
        with self.assertRaisesRegex(ValueError, "observation"):
            self.audit()

    def test_module_path_cannot_escape_implementation_root(self):
        self.record["provenance"]["module_root"] = "/sdk/lib/../candidate"
        with self.assertRaisesRegex(ValueError, "binding"):
            self.audit()

    def test_failed_attempt_logs_are_also_bound_to_evidence(self):
        log = self.root / "failed.log"
        log.write_text("assertion failed")
        self.record["interfaces"]["cpu::fn"]["attempts"] = [
            dict(
                log=log.name, log_sha256=hashlib.sha256(log.read_bytes()).hexdigest(), returncode=-6
            )
        ]
        log.write_text("changed assertion")
        with self.assertRaisesRegex(ValueError, "attempt log digest"):
            self.audit()

    def test_success_requires_measured_and_warmup_attempts(self):
        self.record["interfaces"]["cpu::fn"]["attempts"] = []
        with self.assertRaisesRegex(ValueError, "attempt coverage"):
            self.audit()

    def _rewrite_samples(self, **fields):
        row = self.record["interfaces"]["cpu::fn"]
        for sample in row["samples"]:
            log = self.root / sample["log"]
            raw = {k: v for k, v in sample.items() if k not in ("log", "log_sha256")}
            raw.update(fields)
            log.write_text("BENCHMARK_JSON " + json.dumps(raw) + "\nSTDERR\n")
            sample.clear()
            sample.update(
                raw, log=log.name, log_sha256=hashlib.sha256(log.read_bytes()).hexdigest()
            )
        for attempt in row["attempts"]:
            log = self.root / attempt["log"]
            attempt["log_sha256"] = hashlib.sha256(log.read_bytes()).hexdigest()
        row["mean_ns"] = sum(s["elapsed_ns"] for s in row["samples"]) / row["calls"]

    def test_timer_overhead_is_subtracted_as_recorded(self):
        # Each clock pair's calibrated overhead is removed from the window.
        self._rewrite_samples(
            raw_elapsed_ns=25600 + 256 * 20, timer_pairs=256, timer_overhead_ns=20
        )
        self.assertEqual(self.audit()["interfaces"]["cpu::fn"]["mean_ns"], 100)

    def test_uncorrected_window_cannot_claim_calibration(self):
        self._rewrite_samples(raw_elapsed_ns=25600, timer_pairs=256, timer_overhead_ns=20)
        with self.assertRaisesRegex(ValueError, "timer"):
            self.audit()

    def _warmed(self, **fields):
        self.record["controls"]["cpu_warmup_ns"] = 250000000
        self._rewrite_samples(cpu_warmup_ns=250000000, **fields)

    def test_warmed_serial_sample_carries_the_subtracted_calibration(self):
        self._warmed(
            serial=True, raw_elapsed_ns=25600 + 256 * 20, timer_pairs=256, timer_overhead_ns=20
        )
        self.assertEqual(self.audit()["interfaces"]["cpu::fn"]["mean_ns"], 100)

    def test_warmed_serial_sample_without_calibration_is_rejected(self):
        self._warmed(serial=True)
        with self.assertRaisesRegex(ValueError, "CPU warm-up/calibration"):
            self.audit()

    def test_warmed_batch_sample_needs_no_clock_pair_calibration(self):
        self._warmed(serial=False)
        self.assertEqual(self.audit()["interfaces"]["cpu::fn"]["mean_ns"], 100)

    def test_short_cpu_warmup_is_rejected(self):
        self._warmed(serial=False)
        self.record["controls"]["cpu_warmup_ns"] = 250000001
        with self.assertRaisesRegex(ValueError, "CPU warm-up/calibration"):
            self.audit()

    def _candidate(self, modules):
        self.record["provenance"]["implementation"] = "MainStream"
        self._rewrite_samples(**({} if modules is None else {"loaded_modules": modules}))
        path = self.root / "candidate.json"
        path.write_text(json.dumps(self.record))
        return audit_record(path, "MainStream")

    def test_candidate_process_loading_only_its_own_libraries_is_accepted(self):
        modules = ["/sdk/lib/libcpu.so", "/usr/lib/libglib-2.0.so.0", "linux-vdso.so.1"]
        self.assertEqual(self._candidate(modules)["interfaces"]["cpu::fn"]["mean_ns"], 100)

    def test_candidate_process_must_not_load_nvidia_libraries(self):
        for vendor in (
            "/opt/nvidia/deepstream/deepstream/lib/libnvds_utils.so",
            "/usr/lib/x86_64-linux-gnu/libcuda.so.1",
            "/usr/local/cuda/lib64/libcudart.so.12",
            "/elsewhere/libnvbufsurface.so",
        ):
            with self.subTest(vendor=vendor):
                with self.assertRaisesRegex(ValueError, "vendor"):
                    self._candidate(["/sdk/lib/libcpu.so", vendor])

    def test_candidate_process_must_report_what_it_loaded(self):
        with self.assertRaisesRegex(ValueError, "loaded modules"):
            self._candidate(None)

    def test_incomplete_collection_is_rejected(self):
        del self.record["finished_unix"]
        with self.assertRaisesRegex(ValueError, "unfinished"):
            self.audit()

    def test_instrumented_build_is_rejected(self):
        self.record["controls"]["instrumentation"] = "on"
        with self.assertRaisesRegex(ValueError, "controls"):
            self.audit()


if __name__ == "__main__":
    unittest.main()
