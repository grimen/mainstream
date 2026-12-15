# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Contract tests for the clean-room AMD/portable PipeTuner companion tool.

Derived from DeepStream 9.1 PipeTuner Guide (Pipetuner-guide.html): parameter search
(grid, random, coordinate), portable nvinfer config patching & CONFIG-KEY-AUDIT
validation, hard constraint filtering, Pareto frontier extraction, KITTI accuracy
scoring integration, and reproducible CLI output artifacts.
"""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
TOOL_DIR = REPO_ROOT / "tools" / "pipetuner"
CLI = TOOL_DIR / "tuner.py"
sys.path.insert(0, str(TOOL_DIR))

BASE_NVINFER_CFG = """# Base portable nvinfer config
[property]
gpu-id=0
onnx-file=/models/yolov8s.onnx
batch-size=1
network-mode=2
network-type=0
num-detected-classes=80
cluster-mode=2
interval=0

[class-attrs-all]
pre-cluster-threshold=0.25
nms-iou-threshold=0.45
"""


def _synthetic_evaluator(params: dict) -> dict:
    """Deterministic multi-objective response surface (accuracy vs FPS trade-off)."""
    bs = int(params.get("batch-size", 1))
    thr = float(params.get("pre-cluster-threshold", 0.25))
    interval = int(params.get("interval", 0))
    mode = int(params.get("network-mode", 2))

    # Throughput scales with batch-size, interval, and FP16/INT8 mode.
    mode_mult = {0: 0.65, 1: 1.25, 2: 1.0}[mode]
    fps = (90.0 * (1.0 + 0.45 * (bs - 1)) * (1.0 + 0.35 * interval)) * mode_mult

    # Accuracy peaks near thr=0.30, degrades slightly with interval>0 and INT8.
    mode_acc = {0: 0.84, 1: 0.79, 2: 0.835}[mode]
    map50 = mode_acc - abs(thr - 0.30) * 0.4 - 0.03 * interval
    latency_ms = 1000.0 / max(fps, 1.0) * bs
    vram_mb = 512.0 + 180.0 * bs
    return {
        "fps": round(fps, 3),
        "map50": round(map50, 4),
        "latency_ms": round(latency_ms, 3),
        "vram_mb": round(vram_mb, 1),
    }


class TestPipeTunerAMD(unittest.TestCase):
    def test_grid_search_respects_constraints_and_picks_optimal_feasible_trial(self) -> None:
        import tuner

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            base_cfg = tmp_path / "base_nvinfer.txt"
            base_cfg.write_text(BASE_NVINFER_CFG, encoding="utf-8")
            out_dir = tmp_path / "out"

            spec = {
                "name": "yolov8s-amd-grid",
                "base_nvinfer_config": str(base_cfg),
                "strategy": "grid",
                "search_space": {
                    "batch-size": [1, 4, 8],
                    "pre-cluster-threshold": [0.15, 0.30, 0.50],
                    "network-mode": [0, 2],
                },
                "objective": {"weights": {"map50": 0.7, "fps_norm": 0.3}},
                "constraints": {"min_fps": 150.0, "min_map50": 0.80, "max_vram_mb": 1500.0},
            }

            result = tuner.run_tuning(
                spec,
                output_dir=out_dir,
                evaluator=lambda trial: _synthetic_evaluator(trial["params"]),
            )
            self.assertEqual(result["total_trials"], 18)
            self.assertGreater(result["feasible_trials"], 0)
            best = result["best_trial"]
            self.assertIsNotNone(best)
            self.assertTrue(best["feasible"])
            # batch-size=8 violates max_vram_mb=1500 (512 + 180*8 = 1952)
            self.assertEqual(best["params"]["batch-size"], 4)
            # thr=0.30 maximizes accuracy
            self.assertAlmostEqual(best["params"]["pre-cluster-threshold"], 0.30, places=6)
            self.assertGreaterEqual(best["metrics"]["fps"], 150.0)
            self.assertGreaterEqual(best["metrics"]["map50"], 0.80)
            self.assertLessEqual(best["metrics"]["vram_mb"], 1500.0)

            # Best patched config exists and reflects tuned values in the right sections.
            best_cfg_path = Path(result["best_nvinfer_config"])
            self.assertTrue(best_cfg_path.is_file())
            best_cfg_text = best_cfg_path.read_text(encoding="utf-8")
            self.assertIn("batch-size=4", best_cfg_text)
            self.assertIn("pre-cluster-threshold=0.3", best_cfg_text)

            # Pareto frontier contains only non-dominated feasible trials.
            pareto = result["pareto_frontier"]
            self.assertGreater(len(pareto), 0)
            for p in pareto:
                self.assertTrue(p["feasible"])
                for other in result["trials"]:
                    if not other["feasible"]:
                        continue
                    strictly_dominated = (
                        other["metrics"]["fps"] >= p["metrics"]["fps"]
                        and other["metrics"]["map50"] >= p["metrics"]["map50"]
                        and (
                            other["metrics"]["fps"] > p["metrics"]["fps"]
                            or other["metrics"]["map50"] > p["metrics"]["map50"]
                        )
                    )
                    self.assertFalse(strictly_dominated, f"{p} dominated by {other}")

    def test_random_search_is_reproducible_with_seed(self) -> None:
        import tuner

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            base_cfg = tmp_path / "base.txt"
            base_cfg.write_text(BASE_NVINFER_CFG, encoding="utf-8")
            spec = {
                "name": "seeded-random",
                "base_nvinfer_config": str(base_cfg),
                "strategy": "random",
                "seed": 1337,
                "max_trials": 8,
                "search_space": {
                    "batch-size": [1, 2, 4],
                    "pre-cluster-threshold": {"min": 0.15, "max": 0.45, "step": 0.05},
                    "interval": [0, 1, 2],
                },
                "objective": {"weights": {"map50": 0.6, "fps_norm": 0.4}},
            }
            r1 = tuner.run_tuning(
                spec, tmp_path / "r1", lambda t: _synthetic_evaluator(t["params"])
            )
            r2 = tuner.run_tuning(
                spec, tmp_path / "r2", lambda t: _synthetic_evaluator(t["params"])
            )
            self.assertEqual(
                [t["params"] for t in r1["trials"]], [t["params"] for t in r2["trials"]]
            )
            self.assertEqual(r1["best_trial"]["params"], r2["best_trial"]["params"])

    def test_coordinate_search_improves_over_initial_point(self) -> None:
        import tuner

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            base_cfg = tmp_path / "base.txt"
            base_cfg.write_text(BASE_NVINFER_CFG, encoding="utf-8")
            spec = {
                "name": "coord-refine",
                "base_nvinfer_config": str(base_cfg),
                "strategy": "coordinate",
                "max_trials": 12,
                "search_space": {
                    "batch-size": [1, 2, 4],
                    "pre-cluster-threshold": [0.10, 0.20, 0.30, 0.45],
                    "network-mode": [0, 2],
                },
                "objective": {"weights": {"map50": 0.5, "fps_norm": 0.5}},
            }
            res = tuner.run_tuning(
                spec, tmp_path / "coord", lambda t: _synthetic_evaluator(t["params"])
            )
            self.assertLessEqual(res["total_trials"], 12)
            self.assertGreaterEqual(
                res["best_trial"]["score"],
                res["trials"][0]["score"],
            )

    def test_rejects_tensorrt_only_network_mode_3_and_invalid_configs(self) -> None:
        import tuner

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            base_cfg = tmp_path / "base.txt"
            base_cfg.write_text(BASE_NVINFER_CFG, encoding="utf-8")
            bad_spec = {
                "name": "bad-trt-mode",
                "base_nvinfer_config": str(base_cfg),
                "strategy": "grid",
                "search_space": {"network-mode": [3]},
            }
            with self.assertRaises(ValueError):
                tuner.run_tuning(
                    bad_spec, tmp_path / "out", lambda t: _synthetic_evaluator(t["params"])
                )

    def test_cli_tune_with_external_eval_cmd_and_pareto_subcommand(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            base_cfg = tmp_path / "base.txt"
            base_cfg.write_text(BASE_NVINFER_CFG, encoding="utf-8")
            eval_script = tmp_path / "eval_stub.py"
            eval_script.write_text(
                "\n".join(
                    [
                        "import json, sys",
                        "p = json.loads(open(sys.argv[1]).read())",
                        "bs = int(p.get('batch-size', 1))",
                        "thr = float(p.get('pre-cluster-threshold', 0.25))",
                        "print(json.dumps({'fps': 100.0 * bs, 'map50': 0.85 - abs(thr - 0.30)}))",
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            spec_file = tmp_path / "tune.json"
            spec_file.write_text(
                json.dumps(
                    {
                        "name": "cli-test",
                        "base_nvinfer_config": str(base_cfg),
                        "strategy": "grid",
                        "search_space": {
                            "batch-size": [1, 2],
                            "pre-cluster-threshold": [0.20, 0.30],
                        },
                        "constraints": {"min_fps": 150.0, "min_map50": 0.80},
                    }
                ),
                encoding="utf-8",
            )
            out_dir = tmp_path / "out"
            cmd_tpl = f"{sys.executable} {eval_script} {{params_json}}"
            r_tune = subprocess.run(
                [
                    sys.executable,
                    str(CLI),
                    "tune",
                    "--spec",
                    str(spec_file),
                    "--output",
                    str(out_dir),
                    "--eval-cmd",
                    cmd_tpl,
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_tune.returncode, 0, r_tune.stderr)
            summary = json.loads(r_tune.stdout)
            self.assertEqual(summary["best_trial"]["params"]["batch-size"], 2)
            self.assertAlmostEqual(
                summary["best_trial"]["params"]["pre-cluster-threshold"], 0.30, places=6
            )

            r_pareto = subprocess.run(
                [sys.executable, str(CLI), "pareto", "--trials", str(out_dir / "trials.json")],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_pareto.returncode, 0, r_pareto.stderr)
            pareto = json.loads(r_pareto.stdout)
            self.assertGreaterEqual(len(pareto["pareto_frontier"]), 1)

            # Infeasible constraints must cause non-zero CLI exit code.
            impossible_spec = tmp_path / "impossible.json"
            impossible_spec.write_text(
                json.dumps(
                    {
                        "name": "impossible",
                        "base_nvinfer_config": str(base_cfg),
                        "strategy": "grid",
                        "search_space": {"batch-size": [1]},
                        "constraints": {"min_fps": 99999.0},
                    }
                ),
                encoding="utf-8",
            )
            r_fail = subprocess.run(
                [
                    sys.executable,
                    str(CLI),
                    "tune",
                    "--spec",
                    str(impossible_spec),
                    "--output",
                    str(tmp_path / "out_fail"),
                    "--eval-cmd",
                    cmd_tpl,
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_fail.returncode, 1)


if __name__ == "__main__":
    unittest.main()
