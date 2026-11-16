#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Tests derived from deepstream-app's documented PERF output and benchmark spec."""

from __future__ import annotations

import statistics
import sys
import tempfile
import unittest
from pathlib import Path

REPO = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(REPO / "tools" / "mainstream_cli"))

from mainstream_cli.benchmark import (  # noqa: E402
    median_pipeline_fps,
    parse_perf_samples,
    write_benchmark_config,
)


class PerfContractTest(unittest.TestCase):
    def test_parse_multiple_streams_and_ignore_header(self) -> None:
        output = """
**PERF:  FPS 0 (Avg) FPS 1 (Avg)
**PERF:  29.50 (29.00)\t19.50 (19.00)\t
**PERF:  30.25 (29.75)\t20.25 (19.75)\t
App run successful
"""
        samples = parse_perf_samples(output)
        self.assertEqual(len(samples), 2)
        self.assertEqual(samples[0]["current"], [29.5, 19.5])
        self.assertEqual(samples[0]["average"], [29.0, 19.0])
        self.assertEqual(samples[1]["current"], [30.25, 20.25])

    def test_median_uses_complete_intervals_after_warmup(self) -> None:
        samples = [
            {"current": [100.0], "average": [100.0]},
            {"current": [10.0, 20.0], "average": [10.0, 20.0]},
            {"current": [20.0, 30.0], "average": [20.0, 30.0]},
            {"current": [30.0, 40.0], "average": [30.0, 40.0]},
        ]
        summary = median_pipeline_fps(samples, warmup_samples=1)
        self.assertEqual(summary["sample_count"], 3)
        self.assertEqual(summary["per_source"], [20.0, 30.0])
        self.assertEqual(summary["aggregate"], 50.0)
        self.assertEqual(summary["aggregate"], statistics.median([30.0, 50.0, 70.0]))

    def test_empty_or_partial_samples_do_not_fabricate_fps(self) -> None:
        self.assertEqual(parse_perf_samples("**PERF:  FPS 0 (Avg)\n"), [])
        self.assertEqual(parse_perf_samples("**PERF:  not-a-number\n"), [])
        with self.assertRaises(ValueError):
            median_pipeline_fps([], warmup_samples=0)

    def test_benchmark_config_enables_perf_loop_and_fake_sink_without_editing_source(self) -> None:
        source_text = """[application]
enable-perf-measurement=0
perf-measurement-interval-sec=5
[source0]
enable=1
type=2
uri=file:///tmp/demo.mp4
[sink0]
enable=1
type=2
sync=1
[tests]
file-loop=0
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "pipeline.txt"
            target = Path(tmp) / ".benchmark.txt"
            source.write_text(source_text)
            write_benchmark_config(source, target, interval_sec=1)
            self.assertEqual(source.read_text(), source_text)
            result = target.read_text()
            self.assertIn("enable-perf-measurement=1", result)
            self.assertIn("perf-measurement-interval-sec=1", result)
            self.assertIn("file-loop=1", result)
            self.assertIn("type=1", result)
            self.assertIn("sync=0", result)
            self.assertNotIn("type=2\nsync=1", result)

    def test_yaml_benchmark_overrides_preserve_source_and_use_fake_sink(self) -> None:
        source_text = """application:
  enable-perf-measurement: 0
source0:
  type: 2
  uri: file:///tmp/demo.mp4
sink0:
  enable: 1
  type: 2
  sync: true
"""
        with tempfile.TemporaryDirectory() as tmp:
            source = Path(tmp) / "pipeline.yml"
            target = Path(tmp) / ".benchmark.yml"
            source.write_text(source_text)
            write_benchmark_config(source, target, interval_sec=1)
            self.assertEqual(source.read_text(), source_text)
            result = target.read_text()
            self.assertIn("enable-perf-measurement: 1", result)
            self.assertIn("perf-measurement-interval-sec: 1", result)
            self.assertIn("file-loop: 1", result)
            self.assertIn("type: 2\n  uri:", result)
            self.assertIn("type: 1\n  sync: false", result)


if __name__ == "__main__":
    unittest.main()
