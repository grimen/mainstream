# SPDX-License-Identifier: Apache-2.0
import argparse
import copy
import json
import shutil
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from compare_e2e import audit_run
from environment import sha256
from run_e2e import (
    observe_resources,
    run_one,
    summarize_cell,
    validate_csv,
    validate_pgie,
    validate_result,
)


def observation(fps=30):
    return {
        "status": "complete",
        "sources": 2,
        "measured_seconds": 300,
        "offered_fps_per_source": fps,
        "measured_frames": 18000,
        "pending_frames": 0,
        "identity_errors": 0,
        "invalid_metadata": 0,
        "objects": 100,
        "payloads": 18000,
        "source_rates": [30, 30],
        "source_max_gap_ms": [100, 100],
        "pipeline_fps": 60,
        "pipeline_latency_p50_us": 100,
        "pipeline_latency_p99_us": 500,
        "measurement_started_us": 10000000,
        "measurement_ended_us": 310000000,
        "stopped_us": 310100000,
        "zero_copy_ratio": 1,
    }


class E2ETests(unittest.TestCase):
    def test_loaded_model_and_precision_must_match_claimed_series(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "pgie.txt"
            path.write_text(
                "[property]\nonnx-file=/benchmark/assets/yolov8s.onnx\ncustom-lib-path=/benchmark/assets/libnvdsinfer_custom_impl_Yolo.so\nbatch-size=4\nnetwork-mode=2\ninterval=0\ngpu-id=0\n"
            )
            self.assertEqual(validate_pgie(path, Path("/benchmark"), "yolov8s.onnx", 4), [])
            self.assertTrue(validate_pgie(path, Path("/benchmark"), "yolo11n.onnx", 4))
            self.assertTrue(validate_pgie(path, Path("/benchmark"), "yolov8s.onnx", 8))
            path.write_text(path.read_text().replace("network-mode=2", "network-mode=0"))
            self.assertTrue(validate_pgie(path, Path("/benchmark"), "yolov8s.onnx", 4))

    def test_csv_cannot_relabel_warmup_as_measured_frames(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "frames.csv"
            result = dict(
                sources=1,
                measured_seconds=1,
                measured_frames=1,
                source_rates=[1],
                measurement_started_us=100,
                measurement_ended_us=1000100,
            )
            path.write_text("source,pts,started_us,ended_us,latency_us\n0,0,,50,\n")
            self.assertTrue(validate_csv(path, result, 0))
            path.write_text("source,pts,started_us,ended_us,latency_us\n0,0,,200,\n")
            self.assertEqual(validate_csv(path, result, 0), [])

    def test_resource_sampling_requires_clock_coverage_not_repeated_rows(self):
        result = dict(
            measurement_started_us=1000000, measurement_ended_us=5000000, measured_seconds=4
        )
        rows = [dict(alive=True, monotonic_us=1000000 + i * 1000000) for i in range(4)]
        self.assertTrue(observe_resources(rows, result)["coverage_complete"])
        self.assertFalse(observe_resources([rows[0]] * 4, result)["coverage_complete"])
        rows[-1]["monotonic_us"] = rows[0]["monotonic_us"]
        self.assertFalse(observe_resources(rows, result)["coverage_complete"])

    def test_controller_captures_real_process_and_artifact_digests(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            (root / "assets").mkdir()
            for name in (
                "yolov8s.onnx",
                "sample_1080p_h264_x8.mp4",
                "libnvdsinfer_custom_impl_Yolo.so",
                "labels_coco.txt",
                "msgconv.ini",
            ):
                (root / "assets" / name).write_bytes(b"fixture")
            cell = root / "amd/n1_b1_tracker0"
            cell.mkdir(parents=True)
            (cell / "pgie.txt").write_text("fixture")
            cache = root / "amd/mxr-cache"
            cache.mkdir()
            (cache / "fixture.mxr").write_bytes(b"compiled fixture")
            binary = root / "cpu-process"
            shutil.copyfile(Path(__file__).parent / "fixtures/e2e_process_stub.py", binary)
            binary.chmod(0o755)
            args = argparse.Namespace(
                root=root, binary=binary, runtime="amd", model="yolov8s.onnx", discard_seconds=0
            )
            with patch("run_e2e.telemetry", return_value={"returncode": 0}):
                result = run_one(args, "n1_b1_tracker0", 0, 1, "throughput-1")
            self.assertTrue(result["valid"], result["failures"])
            self.assertGreater(result["process_pid"], 0)
            self.assertTrue(result["resource_summary"]["coverage_complete"])
            self.assertTrue(all(item["sha256"] for item in result["files"].values()))
            self.assertEqual(len(result["assets_sha256"]), 5)
            controls = result["performance_controls"].copy()
            manifest = {
                "runtime": "amd",
                "model": "yolov8s.onnx",
                "environment": {
                    "binary_sha256": result["binary_sha256"],
                    "model_sha256": result["assets_sha256"]["yolov8s.onnx"],
                    "source_clip_sha256": result["assets_sha256"]["sample_1080p_h264_x8.mp4"],
                    "custom_parser_sha256": result["assets_sha256"][
                        "libnvdsinfer_custom_impl_Yolo.so"
                    ],
                    "performance_controls": controls,
                },
            }
            entry = {"cell": cell.name, "mode": "throughput"}

            def audit(run=result, claim=manifest):
                return audit_run(root, claim, entry, run, "throughput-1", 1)

            self.assertTrue(audit()["valid"])
            (cell / "pgie.txt").write_text("changed config")
            self.assertIn("pgie_identity_mismatch", audit()["failures"])
            (cell / "pgie.txt").write_text("fixture")
            changed = copy.deepcopy(manifest)
            changed["environment"]["performance_controls"]["MAINSTREAM_MIGRAPHX_GRAPH"] = "1"
            self.assertIn("performance_controls_mismatch", audit(claim=changed)["failures"])
            graph_run = copy.deepcopy(result)
            graph_run["performance_controls"]["MAINSTREAM_MIGRAPHX_GRAPH"] = "1"
            log = root / result["files"]["log"]["path"]
            original = log.read_text()
            for counters, valid in (
                ("captures=0 replays=0 fallbacks=1 disabled=1", False),
                ("captures=1 replays=7 fallbacks=0 disabled=0", True),
            ):
                log.write_text(original + "mainstream-migraphx-graph: " + counters + "\n")
                graph_run["files"]["log"]["sha256"] = sha256(log)
                graph_run["graph_counters"] = [
                    {
                        key: int(value)
                        for key, value in (item.split("=") for item in counters.split())
                    }
                ]
                checked = audit(graph_run, changed)
                self.assertEqual(checked["valid"], valid, json.dumps(checked["failures"]))
                if not valid:
                    self.assertIn("graph_replay_not_confirmed", checked["failures"])

    def test_requires_full_clock_window_all_sources_and_complete_cohort(self):
        good = observation()
        self.assertEqual(validate_result(good, 2, 300, 30), [])
        for field, value in [
            ("pending_frames", 1),
            ("identity_errors", 1),
            ("invalid_metadata", 1),
            ("payloads", 0),
            ("objects", 0),
            ("stopped_us", 309000000),
            ("source_rates", [30, 0]),
            ("source_max_gap_ms", [100, 31000]),
        ]:
            bad = copy.deepcopy(good)
            bad[field] = value
            with self.subTest(field=field):
                self.assertTrue(validate_result(bad, 2, 300, 30))
        self.assertTrue(validate_result(good, 2, 301, 30))

    def test_throughput_cannot_supply_matched_load_latency(self):
        good = observation(0)
        self.assertTrue(validate_result(good, 2, 300, 0))
        good["pipeline_latency_p50_us"] = good["pipeline_latency_p99_us"] = None
        self.assertEqual(validate_result(good, 2, 300, 0), [])
        self.assertTrue(validate_result(good, 2, 300, 30))
        good["source_rates"][1] = 0
        self.assertTrue(validate_result(good, 2, 300, 0))

    def test_exact_three_valid_runs_with_spread_and_failures_retained(self):
        runs = [{"valid": True, "result": observation()} for _ in range(3)]
        runs[0]["result"]["pipeline_fps"] = 50
        runs[2]["result"]["pipeline_fps"] = 70
        summary = summarize_cell(runs)
        self.assertEqual(summary["pipeline_fps"], 60)
        self.assertEqual(summary["pipeline_fps_range"], [50, 70])
        self.assertFalse(summarize_cell(runs[:2])["valid"])
        runs[1]["valid"] = False
        self.assertFalse(summarize_cell(runs)["valid"])
        self.assertIsNone(summarize_cell(runs)["pipeline_fps"])


if __name__ == "__main__":
    unittest.main()
