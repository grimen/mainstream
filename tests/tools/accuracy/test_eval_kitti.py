# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Contract tests for mainstream KITTI detection accuracy & quantization drift evaluation.

Derived from DeepStream 9.1 Accuracy Tuning (DS_Accuracy.html) KITTI output format
(`gie-kitti-output-dir`) and standard PASCAL VOC / COCO IoU + AP / mAP definitions.
"""

from __future__ import annotations

import json
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

REPO_ROOT = Path(__file__).resolve().parents[3]
TOOL_DIR = REPO_ROOT / "tools" / "accuracy"
CLI = TOOL_DIR / "eval_kitti.py"
sys.path.insert(0, str(TOOL_DIR))


def _kitti_line(
    cls: str, left: float, top: float, right: float, bottom: float, score: float | None = None
) -> str:
    base = (
        f"{cls} 0.0 0 0.0 {left:.2f} {top:.2f} {right:.2f} {bottom:.2f} 0.0 0.0 0.0 0.0 0.0 0.0 0.0"
    )
    if score is not None:
        return f"{base} {score:.4f}"
    return base


class TestAccuracyEvalAMD(unittest.TestCase):
    def test_iou_exact_values_and_degenerate_boxes(self) -> None:
        import eval_kitti

        self.assertAlmostEqual(
            eval_kitti.compute_iou((0, 0, 10, 10), (0, 0, 10, 10)), 1.0, places=9
        )
        self.assertAlmostEqual(
            eval_kitti.compute_iou((0, 0, 10, 10), (10, 10, 20, 20)), 0.0, places=9
        )
        # Overlap 5x10=50, union 100+100-50=150 -> 1/3
        self.assertAlmostEqual(
            eval_kitti.compute_iou((0, 0, 10, 10), (5, 0, 15, 10)), 1.0 / 3.0, places=9
        )
        # Degenerate zero-area box -> 0.0
        self.assertEqual(eval_kitti.compute_iou((5, 5, 5, 10), (0, 0, 10, 10)), 0.0)

    def test_perfect_predictions_score_map_one(self) -> None:
        import eval_kitti

        with tempfile.TemporaryDirectory() as tmp:
            gt_dir = Path(tmp) / "gt"
            pred_dir = Path(tmp) / "pred"
            gt_dir.mkdir()
            pred_dir.mkdir()

            (gt_dir / "000001.txt").write_text(
                "\n".join(
                    [
                        _kitti_line("person", 10, 20, 110, 220),
                        _kitti_line("car", 200, 100, 400, 250),
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            (pred_dir / "000001.txt").write_text(
                "\n".join(
                    [
                        _kitti_line("person", 10, 20, 110, 220, 0.95),
                        _kitti_line("car", 200, 100, 400, 250, 0.90),
                    ]
                )
                + "\n",
                encoding="utf-8",
            )

            report = eval_kitti.evaluate_kitti_dirs(gt_dir, pred_dir)
            self.assertAlmostEqual(report["mAP50"], 1.0, places=6)
            self.assertAlmostEqual(report["mAP50_95"], 1.0, places=6)
            self.assertAlmostEqual(report["per_class"]["person"]["ap"], 1.0, places=6)
            self.assertAlmostEqual(report["per_class"]["car"]["ap"], 1.0, places=6)

    def test_duplicate_detection_is_penalized_as_false_positive(self) -> None:
        import eval_kitti

        with tempfile.TemporaryDirectory() as tmp:
            gt_dir = Path(tmp) / "gt"
            pred_dir = Path(tmp) / "pred"
            gt_dir.mkdir()
            pred_dir.mkdir()

            (gt_dir / "000001.txt").write_text(
                _kitti_line("person", 0, 0, 100, 100) + "\n", encoding="utf-8"
            )
            # Two high-IoU boxes for the single GT box: 1st is TP, 2nd must be FP.
            (pred_dir / "000001.txt").write_text(
                "\n".join(
                    [
                        _kitti_line("person", 0, 0, 100, 100, 0.99),
                        _kitti_line("person", 2, 2, 100, 100, 0.85),
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            report = eval_kitti.evaluate_kitti_dirs(gt_dir, pred_dir)
            cls_m = report["per_class"]["person"]
            self.assertEqual(cls_m["tp"], 1)
            self.assertEqual(cls_m["fp"], 1)
            self.assertAlmostEqual(cls_m["precision"], 0.5, places=6)
            self.assertAlmostEqual(cls_m["recall"], 1.0, places=6)

    def test_quantization_drift_compare_gate_passes_and_fails(self) -> None:
        import eval_kitti

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            gt_dir = tmp_path / "gt"
            fp32_dir = tmp_path / "fp32"
            fp16_dir = tmp_path / "fp16"
            broken_int8_dir = tmp_path / "int8_bad"
            for d in (gt_dir, fp32_dir, fp16_dir, broken_int8_dir):
                d.mkdir()

            (gt_dir / "000001.txt").write_text(
                "\n".join(
                    [
                        _kitti_line("car", 10, 10, 110, 110),
                        _kitti_line("car", 200, 200, 300, 300),
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            # FP32 baseline matches both cars.
            (fp32_dir / "000001.txt").write_text(
                "\n".join(
                    [
                        _kitti_line("car", 10, 10, 110, 110, 0.95),
                        _kitti_line("car", 200, 200, 300, 300, 0.92),
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            # FP16 candidate shifts by 2px (IoU > 0.9) -> zero mAP50 drop.
            (fp16_dir / "000001.txt").write_text(
                "\n".join(
                    [
                        _kitti_line("car", 12, 12, 112, 112, 0.94),
                        _kitti_line("car", 202, 202, 302, 302, 0.91),
                    ]
                )
                + "\n",
                encoding="utf-8",
            )
            # Broken INT8 misses one car -> 0.50 mAP50 drop.
            (broken_int8_dir / "000001.txt").write_text(
                _kitti_line("car", 10, 10, 110, 110, 0.90) + "\n", encoding="utf-8"
            )

            ok = eval_kitti.compare_precision_runs(gt_dir, fp32_dir, fp16_dir, max_map_drop=0.02)
            self.assertTrue(ok["passed"], ok)
            self.assertAlmostEqual(ok["map50_drop"], 0.0, places=6)

            bad = eval_kitti.compare_precision_runs(
                gt_dir, fp32_dir, broken_int8_dir, max_map_drop=0.02
            )
            self.assertFalse(bad["passed"], bad)
            self.assertGreater(bad["map50_drop"], 0.4)

            # CLI exit code honors gate: 0 on pass, 1 on regression.
            r_ok = subprocess.run(
                [
                    sys.executable,
                    str(CLI),
                    "compare",
                    "--gt-dir",
                    str(gt_dir),
                    "--baseline-dir",
                    str(fp32_dir),
                    "--candidate-dir",
                    str(fp16_dir),
                    "--max-drop",
                    "0.02",
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_ok.returncode, 0, r_ok.stderr)
            self.assertTrue(json.loads(r_ok.stdout)["passed"])

            r_bad = subprocess.run(
                [
                    sys.executable,
                    str(CLI),
                    "compare",
                    "--gt-dir",
                    str(gt_dir),
                    "--baseline-dir",
                    str(fp32_dir),
                    "--candidate-dir",
                    str(broken_int8_dir),
                    "--max-drop",
                    "0.02",
                ],
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(r_bad.returncode, 1)


if __name__ == "__main__":
    unittest.main()
