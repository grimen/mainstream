#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Portable KITTI detection accuracy & quantization drift evaluator for mainstream.

Evaluates DeepStream `gie-kitti-output-dir` / `kitti-track-output-dir` label dumps
against KITTI ground truth, computing per-class precision, recall, F1, AP (all-point
interpolated PR AUC), mAP@0.50, and mAP@0.50:0.95, plus FP32 vs FP16/INT8 MIGraphX
accuracy drift gating. Standard library only.
"""

from __future__ import annotations

import argparse
import json
import sys
from collections import defaultdict
from dataclasses import dataclass
from pathlib import Path
from typing import Any


@dataclass(frozen=True)
class Detection:
    label: str
    bbox: tuple[float, float, float, float]  # (left, top, right, bottom)
    score: float = 1.0


def compute_iou(
    box_a: tuple[float, float, float, float],
    box_b: tuple[float, float, float, float],
) -> float:
    """Compute exact 2D axis-aligned IoU between two (left, top, right, bottom) boxes."""
    ax1, ay1, ax2, ay2 = box_a
    bx1, by1, bx2, by2 = box_b
    area_a = max(0.0, ax2 - ax1) * max(0.0, ay2 - ay1)
    area_b = max(0.0, bx2 - bx1) * max(0.0, by2 - by1)
    if area_a <= 0.0 or area_b <= 0.0:
        return 0.0
    ix1 = max(ax1, bx1)
    iy1 = max(ay1, by1)
    ix2 = min(ax2, bx2)
    iy2 = min(ay2, by2)
    inter = max(0.0, ix2 - ix1) * max(0.0, iy2 - iy1)
    if inter <= 0.0:
        return 0.0
    union = area_a + area_b - inter
    return inter / union if union > 0.0 else 0.0


def parse_kitti_file(path: Path) -> list[Detection]:
    """Parse a KITTI label file (15 fields for GT, 16 fields with score for predictions)."""
    dets: list[Detection] = []
    if not path.is_file():
        return dets
    for lineno, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), start=1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split()
        if len(parts) < 8:
            raise ValueError(f"{path}:{lineno}: expected >= 8 KITTI fields, got {len(parts)}")
        label = parts[0]
        left, top, right, bottom = (
            float(parts[4]),
            float(parts[5]),
            float(parts[6]),
            float(parts[7]),
        )
        if right < left or bottom < top:
            raise ValueError(f"{path}:{lineno}: invalid bbox ({left}, {top}, {right}, {bottom})")
        score = float(parts[15]) if len(parts) >= 16 else 1.0
        dets.append(Detection(label=label, bbox=(left, top, right, bottom), score=score))
    return dets


def _compute_ap(recalls: list[float], precisions: list[float]) -> float:
    """All-point continuous interpolated precision-recall area (VOC 2010+ / COCO)."""
    if not recalls:
        return 0.0
    mrec = [0.0, *recalls, 1.0]
    mpre = [0.0, *precisions, 0.0]
    for i in range(len(mpre) - 2, -1, -1):
        if mpre[i] < mpre[i + 1]:
            mpre[i] = mpre[i + 1]
    ap = 0.0
    for i in range(1, len(mrec)):
        if mrec[i] != mrec[i - 1]:
            ap += (mrec[i] - mrec[i - 1]) * mpre[i]
    return ap


def _evaluate_at_iou(
    gt_by_frame: dict[str, list[Detection]],
    pred_by_frame: dict[str, list[Detection]],
    classes: list[str],
    iou_threshold: float,
) -> tuple[float, dict[str, dict[str, Any]]]:
    per_class: dict[str, dict[str, Any]] = {}
    aps: list[float] = []

    for cls in classes:
        gt_cls: dict[str, list[tuple[float, float, float, float]]] = {}
        matched_cls: dict[str, list[bool]] = {}
        total_gt = 0
        for frame, dets in gt_by_frame.items():
            boxes = [d.bbox for d in dets if d.label == cls]
            if boxes:
                gt_cls[frame] = boxes
                matched_cls[frame] = [False] * len(boxes)
                total_gt += len(boxes)

        preds: list[tuple[float, str, tuple[float, float, float, float]]] = []
        for frame, dets in pred_by_frame.items():
            for d in dets:
                if d.label == cls:
                    preds.append((d.score, frame, d.bbox))
        preds.sort(key=lambda item: item[0], reverse=True)

        tp_cum = 0
        fp_cum = 0
        recalls: list[float] = []
        precisions: list[float] = []

        for _score, frame, box in preds:
            gt_boxes = gt_cls.get(frame, [])
            best_iou = 0.0
            best_idx = -1
            for idx, gt_box in enumerate(gt_boxes):
                iou = compute_iou(box, gt_box)
                if iou > best_iou:
                    best_iou = iou
                    best_idx = idx
            if best_idx >= 0 and best_iou >= iou_threshold and not matched_cls[frame][best_idx]:
                matched_cls[frame][best_idx] = True
                tp_cum += 1
            else:
                fp_cum += 1
            recalls.append(tp_cum / total_gt if total_gt > 0 else 0.0)
            precisions.append(tp_cum / (tp_cum + fp_cum))

        ap = _compute_ap(recalls, precisions) if total_gt > 0 else 0.0
        prec = tp_cum / (tp_cum + fp_cum) if (tp_cum + fp_cum) > 0 else 0.0
        rec = tp_cum / total_gt if total_gt > 0 else 0.0
        f1 = (2.0 * prec * rec / (prec + rec)) if (prec + rec) > 0.0 else 0.0
        per_class[cls] = {
            "gt_count": total_gt,
            "pred_count": len(preds),
            "tp": tp_cum,
            "fp": fp_cum,
            "fn": total_gt - tp_cum,
            "precision": prec,
            "recall": rec,
            "f1": f1,
            "ap": ap,
        }
        if total_gt > 0:
            aps.append(ap)

    mean_ap = sum(aps) / len(aps) if aps else 0.0
    return mean_ap, per_class


def evaluate_kitti_dirs(
    gt_dir: str | Path,
    pred_dir: str | Path,
    iou_threshold: float = 0.50,
) -> dict[str, Any]:
    """Evaluate KITTI predictions against ground truth across all frames."""
    gt_path = Path(gt_dir)
    pred_path = Path(pred_dir)
    if not gt_path.is_dir():
        raise FileNotFoundError(f"Ground truth directory not found: {gt_path}")
    if not pred_path.is_dir():
        raise FileNotFoundError(f"Predictions directory not found: {pred_path}")

    frame_names = sorted(
        {p.name for p in gt_path.glob("*.txt")} | {p.name for p in pred_path.glob("*.txt")}
    )
    gt_by_frame: dict[str, list[Detection]] = defaultdict(list)
    pred_by_frame: dict[str, list[Detection]] = defaultdict(list)
    classes_set: set[str] = set()

    for fname in frame_names:
        gts = parse_kitti_file(gt_path / fname)
        preds = parse_kitti_file(pred_path / fname)
        gt_by_frame[fname] = gts
        pred_by_frame[fname] = preds
        for d in gts:
            classes_set.add(d.label)
        for d in preds:
            classes_set.add(d.label)

    classes = sorted(classes_set)
    map_at_thr, per_class = _evaluate_at_iou(gt_by_frame, pred_by_frame, classes, iou_threshold)
    map50, per_class_50 = (
        (map_at_thr, per_class)
        if abs(iou_threshold - 0.50) < 1e-9
        else _evaluate_at_iou(gt_by_frame, pred_by_frame, classes, 0.50)
    )
    coco_thresholds = [0.50 + 0.05 * i for i in range(10)]
    coco_maps = [
        _evaluate_at_iou(gt_by_frame, pred_by_frame, classes, thr)[0] for thr in coco_thresholds
    ]
    map50_95 = sum(coco_maps) / len(coco_maps)

    return {
        "frames": len(frame_names),
        "iou_threshold": iou_threshold,
        "mAP": map_at_thr,
        "mAP50": map50,
        "mAP50_95": map50_95,
        "per_class": per_class,
        "per_class_50": per_class_50,
    }


def compare_precision_runs(
    gt_dir: str | Path,
    baseline_dir: str | Path,
    candidate_dir: str | Path,
    max_map_drop: float = 0.02,
) -> dict[str, Any]:
    """Compare FP32 baseline KITTI outputs against FP16/INT8 candidate outputs."""
    base = evaluate_kitti_dirs(gt_dir, baseline_dir, iou_threshold=0.50)
    cand = evaluate_kitti_dirs(gt_dir, candidate_dir, iou_threshold=0.50)
    map50_drop = base["mAP50"] - cand["mAP50"]
    map50_95_drop = base["mAP50_95"] - cand["mAP50_95"]

    per_class_drops: dict[str, float] = {}
    for cls, metrics in base["per_class"].items():
        cand_ap = cand["per_class"].get(cls, {}).get("ap", 0.0)
        per_class_drops[cls] = metrics["ap"] - cand_ap

    passed = map50_drop <= max_map_drop + 1e-12
    return {
        "passed": passed,
        "max_map_drop": max_map_drop,
        "baseline_map50": base["mAP50"],
        "candidate_map50": cand["mAP50"],
        "map50_drop": map50_drop,
        "baseline_map50_95": base["mAP50_95"],
        "candidate_map50_95": cand["mAP50_95"],
        "map50_95_drop": map50_95_drop,
        "per_class_drops": per_class_drops,
    }


def _cmd_eval(args: argparse.Namespace) -> int:
    report = evaluate_kitti_dirs(args.gt_dir, args.pred_dir, iou_threshold=args.iou)
    print(json.dumps(report, indent=2))
    if args.min_map50 is not None and report["mAP50"] < args.min_map50:
        return 1
    return 0


def _cmd_compare(args: argparse.Namespace) -> int:
    report = compare_precision_runs(
        args.gt_dir, args.baseline_dir, args.candidate_dir, max_map_drop=args.max_drop
    )
    print(json.dumps(report, indent=2))
    return 0 if report["passed"] else 1


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="Mainstream KITTI detection accuracy & quantization drift evaluator."
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_eval = sub.add_parser("eval", help="Compute mAP@0.50, mAP@0.50:0.95, and per-class AP")
    p_eval.add_argument("--gt-dir", required=True, help="KITTI ground truth directory")
    p_eval.add_argument("--pred-dir", required=True, help="KITTI predictions directory")
    p_eval.add_argument("--iou", type=float, default=0.50, help="Primary IoU threshold")
    p_eval.add_argument(
        "--min-map50", type=float, default=None, help="Fail if mAP@0.50 is below threshold"
    )
    p_eval.set_defaults(func=_cmd_eval)

    p_cmp = sub.add_parser("compare", help="Compare FP32 baseline vs FP16/INT8 candidate runs")
    p_cmp.add_argument("--gt-dir", required=True, help="KITTI ground truth directory")
    p_cmp.add_argument("--baseline-dir", required=True, help="FP32 baseline KITTI directory")
    p_cmp.add_argument("--candidate-dir", required=True, help="FP16/INT8 candidate KITTI directory")
    p_cmp.add_argument("--max-drop", type=float, default=0.02, help="Maximum allowed mAP@0.50 drop")
    p_cmp.set_defaults(func=_cmd_compare)

    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    sys.exit(main())
