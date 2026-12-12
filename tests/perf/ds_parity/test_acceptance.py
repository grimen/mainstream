# SPDX-License-Identifier: Apache-2.0
import json
import shlex
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from acceptance import (
    REQUIRED_CELLS,
    evaluate_gates,
    parse_perf_text,
    summarize_runs,
    validate_manifest_pair,
    zero_copy_ratio,
)
from compare_results import direct_series_errors
from direct_metrics import parse_rate
from metadata_check import validate_kitti_text
from resources import snapshot
from run_benchmark import build_configuration, git_revision, runtime_controls


class AcceptanceTests(unittest.TestCase):
    def test_latency_state_preserves_frame_identity_and_incomplete_evidence(self):
        if not shutil.which("cc"):
            self.skipTest("native C compiler required")
        harness = Path(__file__).resolve().parent
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "latency-contract"
            result = subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    str(harness / "test_latency_state.c"),
                    "-lm",
                    "-o",
                    str(binary),
                ],
                capture_output=True,
                text=True,
            )
            self.assertEqual(result.returncode, 0, result.stderr)
            result = subprocess.run([str(binary)], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            self.assertIn("latency contract failures=0", result.stdout)

    def test_provider_benchmark_capture_is_confined_to_warmup(self):
        if not shutil.which("cc"):
            self.skipTest("native C compiler required")
        harness = Path(__file__).resolve().parent
        providers = harness.parents[2] / "src/libs/infer/providers"
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "benchmark"
            command = [
                "cc",
                "-std=c11",
                "-Wall",
                "-Wextra",
                "-Werror",
                f"-I{providers}",
                f"-I{harness / 'fixtures'}",
                str(harness / "provider_bench.c"),
                str(harness / "fixtures/provider_bench_stub.c"),
                "-o",
                str(binary),
            ]
            subprocess.run(command, check=True, capture_output=True, text=True)
            for mode in ("0", "1"):
                with (
                    self.subTest(graph=mode),
                    patch.dict("os.environ", {"MAINSTREAM_MIGRAPHX_GRAPH": mode}),
                ):
                    result = subprocess.run(
                        [str(binary), "model", "cache", "1", "12"], capture_output=True, text=True
                    )
                    self.assertEqual(result.returncode, 0, result.stderr)
                    self.assertIn("OBSERVER calls=12 releases=12", result.stdout)
                    self.assertIn("opens=1 closes=1" if mode == "1" else "opens=0", result.stdout)
                    timed = subprocess.run(
                        [str(binary), "model", "cache", "1", "12", "0.01"],
                        capture_output=True,
                        text=True,
                    )
                    self.assertEqual(timed.returncode, 0, timed.stderr)
                    record = json.loads(
                        next(
                            line[16:]
                            for line in timed.stdout.splitlines()
                            if line.startswith("PROVIDER_RESULT ")
                        )
                    )
                    self.assertGreaterEqual(record["measured_seconds"], 0.01)
                    self.assertGreater(record["completed_calls"], 0)
                    self.assertEqual(record["warmup_calls"], 10)
                    self.assertEqual(record["batch"], 1)
                    self.assertIn("opens=1 closes=1" if mode == "1" else "opens=0", timed.stdout)
                    for failure in ("STUB_HOST_OUTPUT", "STUB_RELEASE_FAIL"):
                        with patch.dict("os.environ", {failure: "1"}):
                            rejected = subprocess.run(
                                [str(binary), "model", "cache", "1", "12"],
                                capture_output=True,
                                text=True,
                            )
                        self.assertNotEqual(rejected.returncode, 0)
                        self.assertNotIn("PROVIDER_RESULT", rejected.stdout)
                        self.assertIn("OBSERVER calls=1 releases=1", rejected.stdout)

                    for actual, capacity in ((1, 4), (2, 4), (3, 4), (4, 4), (16, 16)):
                        with self.subTest(actual=actual, capacity=capacity):
                            result = subprocess.run(
                                [
                                    str(binary),
                                    "model",
                                    "cache",
                                    str(actual),
                                    "12",
                                    "0.001",
                                    str(capacity),
                                ],
                                capture_output=True,
                                text=True,
                            )
                            self.assertEqual(result.returncode, 0, result.stderr)
                            self.assertNotIn("PROVIDER_RESULT ", result.stdout)
                            prefix = "PARTIAL_POLICY_RESULT "
                            record = json.loads(
                                next(
                                    line[len(prefix) :]
                                    for line in result.stdout.splitlines()
                                    if line.startswith(prefix)
                                )
                            )
                            self.assertEqual(record["batch"], actual)
                            self.assertEqual(record["compiled_batch"], capacity)
                            self.assertEqual(record["batch_policy"], "fixed_capacity")
                            self.assertEqual(record["warmup_calls"], 10)
                            self.assertIn(
                                f"BENCH_CONFIG mode=1 capacity={capacity} program_batch={capacity} input_batch={actual} program_gets=1",
                                result.stdout,
                            )
                    full = subprocess.run(
                        [str(binary), "model", "cache", "16", "12", "0.001"],
                        capture_output=True,
                        text=True,
                    )
                    self.assertEqual(full.returncode, 0, full.stderr)
                    prefix = "PROVIDER_RESULT "
                    record = json.loads(
                        next(
                            line[len(prefix) :]
                            for line in full.stdout.splitlines()
                            if line.startswith(prefix)
                        )
                    )
                    self.assertEqual(record["batch"], 16)
                    self.assertEqual(record["compiled_batch"], 16)
                    self.assertEqual(record["batch_policy"], "actual_batch")
                    self.assertIs(record.get("output_batch_verified"), True)
                    self.assertIn(
                        "BENCH_CONFIG mode=0 capacity=16 program_batch=16 input_batch=16 program_gets=1",
                        full.stdout,
                    )
                    with patch.dict("os.environ", {"STUB_WRONG_OUTPUT_BATCH": "1"}):
                        wrong = subprocess.run(
                            [str(binary), "model", "cache", "16", "12", "0.001"],
                            capture_output=True,
                            text=True,
                        )
                    self.assertNotEqual(wrong.returncode, 0)
                    self.assertNotIn("PROVIDER_RESULT ", wrong.stdout)
                    self.assertIn("OBSERVER calls=1 releases=1", wrong.stdout)
                    for capacity in ("0", "-1", "17", "2", "4invalid"):
                        rejected = subprocess.run(
                            [str(binary), "model", "cache", "3", "12", "0.001", capacity],
                            capture_output=True,
                            text=True,
                        )
                        self.assertNotEqual(rejected.returncode, 0)
                        self.assertNotIn("_RESULT ", rejected.stdout)

    def test_performance_controls_bind_experimental_configuration(self):
        controls = {
            "GPU_MAX_HW_QUEUES": "8",
            "MAINSTREAM_MIGRAPHX_GRAPH": "1",
            "MAINSTREAM_NVINFER_OVERLAP": "0",
            "MAINSTREAM_NVINFER_TIMING": "1",
            "HSA_ENABLE_SDMA": "0",
            "HSA_ENABLE_PEER_SDMA": "1",
            "HIP_HOST_COHERENT": "0",
        }
        with patch.dict("os.environ", controls | {"UNRELATED_SECRET": "omit"}, clear=True):
            self.assertEqual(runtime_controls(), controls)
        with patch.dict("os.environ", {}, clear=True):
            self.assertEqual(runtime_controls(), {name: None for name in controls})

    def test_direct_graph_mode_must_match_pipeline_configuration(self):
        manifest = {
            "model": "model.onnx",
            "environment": {
                "model_sha256": "digest",
                "performance_controls": {"MAINSTREAM_MIGRAPHX_GRAPH": "1"},
            },
        }
        series = {
            "model": "model.onnx",
            "model_sha256": "digest",
            "performance_controls": {"amd": {"MAINSTREAM_MIGRAPHX_GRAPH": "1"}},
        }
        self.assertEqual(direct_series_errors(manifest, series), [])
        series["performance_controls"]["amd"]["MAINSTREAM_MIGRAPHX_GRAPH"] = "0"
        self.assertIn("direct_graph_control_mismatch", direct_series_errors(manifest, series))
        series["performance_controls"]["amd"]["MAINSTREAM_MIGRAPHX_GRAPH"] = "1"
        manifest["environment"]["performance_controls"]["HSA_ENABLE_SDMA"] = "0"
        series["performance_controls"]["amd"]["HSA_ENABLE_SDMA"] = "1"
        self.assertIn("direct_copy_control_mismatch", direct_series_errors(manifest, series))
        del series["performance_controls"]["amd"]["HSA_ENABLE_SDMA"]
        self.assertIn("direct_copy_control_mismatch", direct_series_errors(manifest, series))
        del manifest["environment"]["performance_controls"]
        del series["performance_controls"]
        self.assertEqual(direct_series_errors(manifest, series), [])
        series["model_sha256"] = "other"
        self.assertIn("direct_model_identity_mismatch", direct_series_errors(manifest, series))

    def test_stage_benchmark_preserves_finite_eos_buffer_count(self):
        if not shutil.which("cc") or not shutil.which("pkg-config"):
            self.skipTest("native compiler and GStreamer development packages are required")
        flags = subprocess.run(
            ["pkg-config", "--cflags", "--libs", "gstreamer-1.0"],
            capture_output=True,
            text=True,
            check=False,
        )
        if flags.returncode:
            self.skipTest("GStreamer development packages are required")
        with tempfile.TemporaryDirectory() as directory:
            binary = Path(directory) / "stage_bench"
            source = Path(__file__).with_name("stage_bench.c")
            subprocess.run(
                [
                    "cc",
                    "-std=c11",
                    "-O2",
                    "-Wall",
                    "-Wextra",
                    "-Werror",
                    str(source),
                    "-o",
                    str(binary),
                    *shlex.split(flags.stdout),
                ],
                check=True,
            )
            result = subprocess.run(
                [
                    str(binary),
                    "1",
                    "0",
                    "0",
                    "fakesrc num-buffers=3 ! identity name=measure ! fakesink sync=false",
                ],
                capture_output=True,
                text=True,
                timeout=10,
                check=False,
            )
            self.assertEqual(result.returncode, 2, result.stderr)
            summary = json.loads(result.stdout.splitlines()[-1])
            self.assertEqual(summary["buffers"], 3)
            self.assertEqual(summary["status"], "incomplete")

    def test_resource_snapshot_preserves_units_and_deduplicates_drm_clients(self):
        with tempfile.TemporaryDirectory() as directory:
            proc = Path(directory)
            process = proc / "123"
            (process / "fd").mkdir(parents=True)
            (process / "fdinfo").mkdir()
            (process / "status").write_text(
                "Name:\tdeepstream-app\nVmRSS:\t1234 kB\nVmSize:\t9999 kB\n"
                "VmPin:\t16 kB\nVmLck:\t0 kB\nThreads:\t7\n"
            )
            client = (
                "drm-driver:\tamdgpu\ndrm-pdev:\t0000:03:00.0\n"
                "drm-client-id:\t12\ndrm-memory-vram:\t2048 KiB\n"
                "drm-memory-gtt:\t64 KiB\n"
            )
            for fd in (3, 4):
                (process / "fd" / str(fd)).touch()
                (process / "fdinfo" / str(fd)).write_text(client)
            result = snapshot(123, proc)
            self.assertTrue(result["alive"])
            self.assertEqual(result["rss_kib"], 1234)
            self.assertEqual(result["pinned_kib"], 16)
            self.assertEqual(result["locked_kib"], 0)
            self.assertEqual(result["fds"], 2)
            self.assertEqual(len(result["drm_clients"]), 1)
            self.assertEqual(result["drm_clients"][0]["drm-memory-vram"], "2048 KiB")
            self.assertFalse(snapshot(456, proc)["alive"])

    def test_build_configuration_records_optimization_flags(self):
        with tempfile.TemporaryDirectory() as directory:
            build = Path(directory)
            app = build / "apps/mainstream-app/deepstream-app"
            app.parent.mkdir(parents=True)
            app.touch()
            self.assertEqual(build_configuration(app), {})
            cache = build / "CMakeCache.txt"
            cache.write_text(
                "//Build configuration\nCMAKE_BUILD_TYPE:STRING=Release\n"
                "CMAKE_C_COMPILER:FILEPATH=/usr/bin/cc\n"
                "CMAKE_C_FLAGS:STRING=-fno-omit-frame-pointer\n"
                "CMAKE_C_FLAGS_RELEASE:STRING=-O3 -DNDEBUG\n"
                "CMAKE_HIP_FLAGS_RELEASE:STRING=-O3 -DNDEBUG\n"
                "UNRELATED_SETTING:STRING=ignored\n"
            )
            configuration = build_configuration(app)
            self.assertEqual(configuration["settings"]["CMAKE_BUILD_TYPE"], "Release")
            self.assertEqual(configuration["settings"]["CMAKE_C_FLAGS_RELEASE"], "-O3 -DNDEBUG")
            self.assertNotIn("UNRELATED_SETTING", configuration["settings"])
            first_hash = configuration["cache_sha256"]
            cache.write_text(cache.read_text().replace("-O3", "-O0"))
            self.assertNotEqual(build_configuration(app)["cache_sha256"], first_hash)

    def test_source_snapshot_does_not_inherit_parent_revision(self):
        with tempfile.TemporaryDirectory() as directory:
            repo = Path(directory)
            subprocess.run(["git", "init", "-q", str(repo)], check=True)
            subprocess.run(
                [
                    "git",
                    "-C",
                    str(repo),
                    "-c",
                    "user.name=Fixture",
                    "-c",
                    "user.email=fixture@example.invalid",
                    "-c",
                    "commit.gpgsign=false",
                    "commit",
                    "-qm",
                    "fixture",
                    "--allow-empty",
                ],
                check=True,
            )
            snapshot = repo / "untracked-source-copy"
            snapshot.mkdir()
            self.assertIsNotNone(git_revision(repo))
            self.assertIsNone(git_revision(snapshot))

    def test_parse_discards_warmup_and_requires_all_sources(self):
        text = "**PERF: FPS 0 (Avg)\n" + "".join(
            f"**PERF:  {i:.2f} (10.00)\t{i + 1:.2f} (11.00)\t\n" for i in range(1, 14)
        )
        text += (
            "mainstream-app: sources=2 sinks=1 buffers=26 batch-meta=26 gpu0-mux=26 "
            "host-mux=0 gpu0-infer-in=26 host-infer-in=0 gpu0-hip-compose=26 "
            "va-direct-import=26 va-host-bridge=0\nApp run successful\n"
        )
        result = parse_perf_text(text, sources=2, discard_seconds=10, measured_seconds=3)
        self.assertTrue(result["valid"], result["failures"])
        self.assertEqual(result["sample_count"], 13)
        self.assertEqual(result["stable_sample_count"], 3)
        self.assertAlmostEqual(result["aggregate_fps"], 25.0)
        self.assertEqual(result["per_source_fps"], [12.0, 13.0])
        self.assertAlmostEqual(zero_copy_ratio(result["device_stats"]), 1.0)

    def test_zero_progress_is_not_filtered_out(self):
        text = "**PERF:  1.00 (1.00)\t0.00 (0.00)\t\n" * 12 + "App run successful\n"
        result = parse_perf_text(text, sources=2, discard_seconds=10, measured_seconds=3)
        self.assertFalse(result["valid"])
        self.assertIn("zero_stable_fps", result["failures"])

    def test_sustained_starvation_is_invalid(self):
        rows = ["**PERF:  2.00 (2.00)\t2.00 (2.00)\t\n"] * 2
        rows += ["**PERF:  2.00 (2.00)\t0.00 (0.00)\t\n"] * 31
        result = parse_perf_text("".join(rows) + "App run successful\n", 2, 0, 30)
        self.assertFalse(result["valid"])
        self.assertIn("source_starvation:1", result["failures"])

    def test_manifest_pair_requires_complete_matching_series(self):
        manifest = {
            "model": "yolo11n.onnx",
            "measured_seconds": 300,
            "environment": {"model_sha256": "abc"},
            "cells": [{"cell": cell, "warmup": {"returncode": 0}} for cell in REQUIRED_CELLS],
        }
        self.assertEqual(validate_manifest_pair(manifest, manifest), [])
        incomplete = dict(manifest, cells=manifest["cells"][:1])
        self.assertIn("amd_required_cells", validate_manifest_pair(incomplete, manifest))
        duplicate = dict(manifest, cells=manifest["cells"] + manifest["cells"][:1])
        self.assertIn("amd_required_cells", validate_manifest_pair(duplicate, manifest))
        other = dict(manifest, model="yolov8s.onnx")
        self.assertIn("model_name_mismatch", validate_manifest_pair(manifest, other))
        failed_warmup = dict(manifest)
        failed_warmup["cells"] = [dict(cell) for cell in manifest["cells"]]
        failed_warmup["cells"][0]["warmup"]["returncode"] = 1
        self.assertTrue(validate_manifest_pair(failed_warmup, manifest))

    def test_kitti_metadata_validation(self):
        record = "person 0.0 0 0.0 1.0 2.0 30.0 40.0 0 0 0 0 0 0 0 0.9\n"
        valid, invalid = validate_kitti_text(record)
        self.assertEqual((valid, invalid), (1, []))
        for bad in (
            record.replace("0.9", "-0.1"),
            record.replace("0.9", "1.1"),
            record.replace("0.9", "nan"),
            record.replace("30.0", "inf"),
            record.replace("30.0", "0.0"),
            "not-a-detection\n",
        ):
            with self.subTest(bad=bad):
                self.assertEqual(validate_kitti_text(bad), (0, [1]))

    def test_direct_rate_parsers_use_backend_specific_values(self):
        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "direct.log"
            path.write_text("Summary:\nRate: 246.5 inferences/sec\n")
            self.assertEqual(parse_rate(path, "amd"), 246.5)
            path.write_text("Throughput: 803.92 qps\n")
            self.assertEqual(parse_rate(path, "nvidia"), 803.92)
            self.assertEqual(parse_rate(path, "nvidia", batch=4), 4 * 803.92)
            path.write_text("Rate: 123.5 inferences/sec\n")
            self.assertEqual(parse_rate(path, "amd", batch=8), 123.5)
            path.write_text("no timing result\n")
            self.assertIsNone(parse_rate(path, "amd"))

    def test_three_valid_runs_are_required(self):
        runs = [
            {"valid": True, "aggregate_fps": 100.0},
            {"valid": True, "aggregate_fps": 120.0},
            {"valid": True, "aggregate_fps": 110.0},
        ]
        summary = summarize_runs(runs)
        self.assertEqual(summary["valid_run_count"], 3)
        self.assertEqual(summary["pipeline_fps"], 110.0)
        self.assertEqual(summary["run_fps_min"], 100.0)
        self.assertEqual(summary["run_fps_max"], 120.0)
        self.assertIsNone(summarize_runs(runs[:2])["pipeline_fps"])
        self.assertIsNone(summarize_runs(runs + [{"valid": False}])["pipeline_fps"])

    def test_zero_copy_counts_decode_host_bridges(self):
        stats = {
            "buffers": 100,
            "gpu0_infer": 100,
            "host_mux": 0,
            "host_infer": 0,
            "va_direct_import": 90,
            "va_host_bridge": 10,
        }
        self.assertAlmostEqual(zero_copy_ratio(stats), 0.9)
        self.assertIsNone(zero_copy_ratio({"buffers": 100, "gpu0_infer": 100}))

    def test_gate_thresholds_and_unmeasured_are_distinct(self):
        gates = evaluate_gates(
            amd_infer=80.0,
            nvidia_infer=100.0,
            amd_p99=15.0,
            nvidia_p99=10.0,
            zero_copy=0.95,
        )
        self.assertEqual(gates["infer_fps"]["status"], "pass")
        self.assertEqual(gates["pipeline_latency_p99"]["status"], "pass")
        self.assertEqual(gates["zero_copy_ratio"]["status"], "pass")
        gates = evaluate_gates(
            amd_infer=79.0,
            nvidia_infer=100.0,
            amd_p99=16.0,
            nvidia_p99=10.0,
            zero_copy=0.94,
        )
        self.assertEqual(gates["infer_fps"]["status"], "fail")
        self.assertEqual(gates["pipeline_latency_p99"]["status"], "fail")
        self.assertEqual(gates["zero_copy_ratio"]["status"], "fail")
        gates = evaluate_gates(
            amd_infer=None,
            nvidia_infer=100.0,
            amd_p99=None,
            nvidia_p99=10.0,
            zero_copy=None,
        )
        self.assertEqual(gates["infer_fps"]["status"], "unmeasured")
        self.assertEqual(gates["pipeline_latency_p99"]["status"], "unmeasured")
        self.assertEqual(gates["zero_copy_ratio"]["status"], "unmeasured")


if __name__ == "__main__":
    unittest.main()
