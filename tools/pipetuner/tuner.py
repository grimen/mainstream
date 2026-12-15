#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Clean-room AMD/portable PipeTuner pipeline parameter search & optimization tool.

Tunes mainstream/DeepStream nvinfer and pipeline parameters (`batch-size`,
`network-mode`, `cluster-mode`, `interval`, `pre-cluster-threshold`,
`nms-iou-threshold`, etc.) via grid, seeded random, or coordinate-descent search,
validating every candidate config against `CONFIG-KEY-AUDIT.md`, enforcing hard
constraints (`min_fps`, `min_map50`, `max_latency_ms`, `max_vram_mb`), and
computing the accuracy-vs-throughput Pareto frontier. Standard library only.
"""

from __future__ import annotations

import argparse
import itertools
import json
import random
import shlex
import subprocess
import sys
from collections.abc import Callable
from pathlib import Path
from typing import Any

REPO_ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO_ROOT / "tools" / "inference_builder_amd"))
import builder  # noqa: E402

CLASS_ATTR_KEYS = frozenset(
    {
        "pre-cluster-threshold",
        "post-cluster-threshold",
        "nms-iou-threshold",
        "eps",
        "group-threshold",
        "dbscan-min-score",
        "minBoxes",
        "topk",
        "detected-min-w",
        "detected-min-h",
        "detected-max-w",
        "detected-max-h",
    }
)


def _expand_axis(spec_val: Any) -> list[Any]:
    """Expand a discrete list or {min, max, step} range into candidate values."""
    if isinstance(spec_val, list):
        if not spec_val:
            raise ValueError("Search space axis list must not be empty")
        return list(spec_val)
    if isinstance(spec_val, dict):
        lo = float(spec_val["min"])
        hi = float(spec_val["max"])
        step = float(spec_val["step"])
        if step <= 0.0 or hi < lo:
            raise ValueError(f"Invalid range axis: {spec_val}")
        vals: list[float] = []
        k = 0
        while True:
            v = round(lo + k * step, 10)
            if v > hi + 1e-9:
                break
            vals.append(v)
            k += 1
        if not vals:
            raise ValueError(f"Range axis produced no values: {spec_val}")
        return vals
    raise ValueError(f"Unsupported search axis definition: {spec_val!r}")


def _format_val(val: Any) -> str:
    if isinstance(val, bool):
        return "1" if val else "0"
    if isinstance(val, float):
        return f"{val:g}"
    return str(val)


def patch_nvinfer_config(base_text: str, params: dict[str, Any]) -> str:
    """Apply parameter assignments to an nvinfer INI config in [property] / [class-attrs-all]."""
    prop_updates = {k: _format_val(v) for k, v in params.items() if k not in CLASS_ATTR_KEYS}
    cls_updates = {k: _format_val(v) for k, v in params.items() if k in CLASS_ATTR_KEYS}

    out_lines: list[str] = []
    section = ""
    seen_prop: set[str] = set()
    seen_cls: set[str] = set()

    def _flush_missing(sec: str) -> None:
        if sec == "property":
            for k, v in prop_updates.items():
                if k not in seen_prop:
                    out_lines.append(f"{k}={v}")
                    seen_prop.add(k)
        elif sec == "class-attrs-all":
            for k, v in cls_updates.items():
                if k not in seen_cls:
                    out_lines.append(f"{k}={v}")
                    seen_cls.add(k)

    for raw in base_text.splitlines():
        stripped = raw.strip()
        if stripped.startswith("[") and stripped.endswith("]"):
            _flush_missing(section)
            section = stripped[1:-1].strip().lower()
            out_lines.append(raw)
            continue
        if "=" in stripped and not stripped.startswith("#") and not stripped.startswith(";"):
            key, _ = stripped.split("=", 1)
            k = key.strip()
            if section == "property" and k in prop_updates:
                out_lines.append(f"{k}={prop_updates[k]}")
                seen_prop.add(k)
                continue
            if section == "class-attrs-all" and k in cls_updates:
                out_lines.append(f"{k}={cls_updates[k]}")
                seen_cls.add(k)
                continue
        out_lines.append(raw)

    _flush_missing(section)

    if prop_updates and any(k not in seen_prop for k in prop_updates):
        out_lines.append("")
        out_lines.append("[property]")
        _flush_missing("property")
    if cls_updates and any(k not in seen_cls for k in cls_updates):
        out_lines.append("")
        out_lines.append("[class-attrs-all]")
        _flush_missing("class-attrs-all")

    return "\n".join(out_lines) + "\n"


def _check_constraints(metrics: dict[str, Any], constraints: dict[str, Any]) -> list[str]:
    violations: list[str] = []
    if "min_fps" in constraints and float(metrics.get("fps", 0.0)) < float(constraints["min_fps"]):
        violations.append(f"fps {metrics.get('fps')} < min_fps {constraints['min_fps']}")
    if "min_map50" in constraints and float(metrics.get("map50", 0.0)) < float(
        constraints["min_map50"]
    ):
        violations.append(f"map50 {metrics.get('map50')} < min_map50 {constraints['min_map50']}")
    if "max_latency_ms" in constraints and float(metrics.get("latency_ms", 0.0)) > float(
        constraints["max_latency_ms"]
    ):
        violations.append(
            f"latency_ms {metrics.get('latency_ms')} > max_latency_ms {constraints['max_latency_ms']}"
        )
    if "max_vram_mb" in constraints and float(metrics.get("vram_mb", 0.0)) > float(
        constraints["max_vram_mb"]
    ):
        violations.append(
            f"vram_mb {metrics.get('vram_mb')} > max_vram_mb {constraints['max_vram_mb']}"
        )
    return violations


def _score_trials(trials: list[dict[str, Any]], objective: dict[str, Any]) -> None:
    weights = objective.get("weights") or {"map50": 0.6, "fps_norm": 0.4}
    w_map = float(weights.get("map50", 0.6))
    w_fps = float(weights.get("fps_norm", 0.4))
    max_fps = max((float(t["metrics"].get("fps", 0.0)) for t in trials), default=1.0)
    if max_fps <= 0.0:
        max_fps = 1.0
    for t in trials:
        fps_norm = float(t["metrics"].get("fps", 0.0)) / max_fps
        map50 = float(t["metrics"].get("map50", 0.0))
        t["score"] = round(w_map * map50 + w_fps * fps_norm, 6)


def compute_pareto_frontier(trials: list[dict[str, Any]]) -> list[dict[str, Any]]:
    """Return non-dominated feasible trials maximizing both (fps, map50)."""
    feasible = [t for t in trials if t.get("feasible", True)]
    frontier: list[dict[str, Any]] = []
    for cand in feasible:
        c_fps = float(cand["metrics"].get("fps", 0.0))
        c_map = float(cand["metrics"].get("map50", 0.0))
        dominated = False
        for other in feasible:
            if other is cand:
                continue
            o_fps = float(other["metrics"].get("fps", 0.0))
            o_map = float(other["metrics"].get("map50", 0.0))
            if o_fps >= c_fps and o_map >= c_map and (o_fps > c_fps or o_map > c_map):
                dominated = True
                break
        if not dominated:
            frontier.append(cand)
    frontier.sort(
        key=lambda t: (float(t["metrics"].get("fps", 0.0)), float(t["metrics"].get("map50", 0.0)))
    )
    return frontier


def _evaluate_trial(
    idx: int,
    params: dict[str, Any],
    base_text: str,
    out_path: Path,
    constraints: dict[str, Any],
    evaluator: Callable[[dict[str, Any]], dict[str, Any]],
) -> dict[str, Any]:
    patched = patch_nvinfer_config(base_text, params)
    audit = builder.validate_nvinfer_config(patched)
    if not audit["valid"]:
        raise ValueError(f"Trial {idx} produced invalid portable nvinfer config: {audit['errors']}")

    trial_dir = out_path / f"trial_{idx:04d}"
    trial_dir.mkdir(parents=True, exist_ok=True)
    cfg_path = trial_dir / "nvdsinfer_config.txt"
    params_path = trial_dir / "params.json"
    cfg_path.write_text(patched, encoding="utf-8")
    params_path.write_text(json.dumps(params, indent=2) + "\n", encoding="utf-8")

    trial_ctx = {
        "trial_id": idx,
        "trial_dir": str(trial_dir),
        "nvinfer_config": str(cfg_path),
        "params_json": str(params_path),
        "params": dict(params),
    }
    metrics = evaluator(trial_ctx)
    violations = _check_constraints(metrics, constraints)
    return {
        **trial_ctx,
        "metrics": metrics,
        "feasible": len(violations) == 0,
        "violations": violations,
    }


def _generate_candidates(
    axes: dict[str, list[Any]], strategy: str, max_trials: int | None, seed: int
) -> list[dict[str, Any]]:
    keys = sorted(axes.keys())
    if strategy == "grid":
        combos = [dict(zip(keys, vals)) for vals in itertools.product(*(axes[k] for k in keys))]
        return combos[:max_trials] if max_trials is not None else combos
    if strategy == "random":
        rng = random.Random(seed)
        budget = max_trials if max_trials is not None else 10
        seen: set[tuple[Any, ...]] = set()
        total_space = 1
        for k in keys:
            total_space *= len(axes[k])
        target = min(budget, total_space)
        out: list[dict[str, Any]] = []
        while len(out) < target:
            choice = tuple(rng.choice(axes[k]) for k in keys)
            if choice not in seen:
                seen.add(choice)
                out.append(dict(zip(keys, choice)))
        return out
    raise ValueError(f"Unsupported search strategy: {strategy!r}")


def run_tuning(
    spec: dict[str, Any],
    output_dir: str | Path,
    evaluator: Callable[[dict[str, Any]], dict[str, Any]],
) -> dict[str, Any]:
    """Run PipeTuner search, enforce constraints, and write summary/Pareto/best config."""
    name = spec.get("name") or "pipetuner-run"
    base_cfg_path = Path(spec["base_nvinfer_config"])
    base_text = base_cfg_path.read_text(encoding="utf-8")
    raw_space = spec.get("search_space")
    if not isinstance(raw_space, dict) or not raw_space:
        raise ValueError("Spec requires a non-empty 'search_space' mapping")
    axes = {k: _expand_axis(v) for k, v in raw_space.items()}
    strategy = str(spec.get("strategy", "grid")).lower()
    constraints = spec.get("constraints") or {}
    objective = spec.get("objective") or {}
    max_trials = spec.get("max_trials")
    seed = int(spec.get("seed", 42))

    out_path = Path(output_dir)
    out_path.mkdir(parents=True, exist_ok=True)

    trials: list[dict[str, Any]] = []
    if strategy == "coordinate":
        keys = sorted(axes.keys())
        budget = int(max_trials) if max_trials is not None else sum(len(v) for v in axes.values())
        current = {k: axes[k][0] for k in keys}
        evaluated: set[tuple[Any, ...]] = {tuple(current[k] for k in keys)}
        trials.append(_evaluate_trial(0, current, base_text, out_path, constraints, evaluator))
        _score_trials(trials, objective)
        best_so_far = trials[0]

        improved = True
        while improved and len(trials) < budget:
            improved = False
            for k in keys:
                for val in axes[k]:
                    if len(trials) >= budget:
                        break
                    cand = dict(best_so_far["params"])
                    cand[k] = val
                    sig = tuple(cand[kk] for kk in keys)
                    if sig in evaluated:
                        continue
                    evaluated.add(sig)
                    tr = _evaluate_trial(
                        len(trials), cand, base_text, out_path, constraints, evaluator
                    )
                    trials.append(tr)
                    _score_trials(trials, objective)
                    if tr["feasible"] and (
                        not best_so_far["feasible"] or tr["score"] > best_so_far["score"]
                    ):
                        best_so_far = tr
                        improved = True
    else:
        candidates = _generate_candidates(axes, strategy, max_trials, seed)
        for idx, params in enumerate(candidates):
            trials.append(_evaluate_trial(idx, params, base_text, out_path, constraints, evaluator))
        _score_trials(trials, objective)

    feasible_trials = [t for t in trials if t["feasible"]]
    best_trial = max(feasible_trials, key=lambda t: t["score"]) if feasible_trials else None
    pareto = compute_pareto_frontier(trials)

    best_cfg_out: str | None = None
    if best_trial is not None:
        dst = out_path / "best_nvinfer_config.txt"
        dst.write_text(
            Path(best_trial["nvinfer_config"]).read_text(encoding="utf-8"), encoding="utf-8"
        )
        best_cfg_out = str(dst)

    summary = {
        "name": name,
        "strategy": strategy,
        "total_trials": len(trials),
        "feasible_trials": len(feasible_trials),
        "best_trial": best_trial,
        "best_nvinfer_config": best_cfg_out,
        "pareto_frontier": pareto,
        "trials": trials,
    }
    (out_path / "trials.json").write_text(json.dumps(trials, indent=2) + "\n", encoding="utf-8")
    (out_path / "pareto.json").write_text(json.dumps(pareto, indent=2) + "\n", encoding="utf-8")
    (out_path / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", encoding="utf-8")
    return summary


def _make_cmd_evaluator(cmd_template: str) -> Callable[[dict[str, Any]], dict[str, Any]]:
    def _run(trial_ctx: dict[str, Any]) -> dict[str, Any]:
        rendered = cmd_template.format(
            trial_dir=trial_ctx["trial_dir"],
            nvinfer_config=trial_ctx["nvinfer_config"],
            params_json=trial_ctx["params_json"],
        )
        argv = shlex.split(rendered)
        proc = subprocess.run(argv, capture_output=True, text=True, check=False, timeout=300)
        if proc.returncode != 0:
            raise RuntimeError(
                f"Evaluator command failed ({proc.returncode}): {proc.stderr.strip()}"
            )
        return json.loads(proc.stdout)

    return _run


def _cmd_tune(args: argparse.Namespace) -> int:
    spec = json.loads(Path(args.spec).read_text(encoding="utf-8"))
    if not args.eval_cmd:
        raise ValueError("--eval-cmd is required for CLI tuning")
    summary = run_tuning(spec, args.output, _make_cmd_evaluator(args.eval_cmd))
    print(json.dumps(summary, indent=2))
    return 0 if summary["best_trial"] is not None else 1


def _cmd_pareto(args: argparse.Namespace) -> int:
    trials = json.loads(Path(args.trials).read_text(encoding="utf-8"))
    frontier = compute_pareto_frontier(trials)
    print(json.dumps({"total_trials": len(trials), "pareto_frontier": frontier}, indent=2))
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        description="AMD/portable PipeTuner: multi-objective DeepStream/mainstream pipeline tuner."
    )
    sub = parser.add_subparsers(dest="command", required=True)

    p_tune = sub.add_parser("tune", help="Run parameter tuning search over an nvinfer config")
    p_tune.add_argument("--spec", required=True, help="Tuning spec JSON")
    p_tune.add_argument(
        "--output", required=True, help="Output directory for trials and best config"
    )
    p_tune.add_argument(
        "--eval-cmd",
        required=True,
        help="Command template emitting JSON metrics; supports {trial_dir}, {nvinfer_config}, {params_json}",
    )
    p_tune.set_defaults(func=_cmd_tune)

    p_par = sub.add_parser(
        "pareto", help="Compute accuracy-vs-FPS Pareto frontier from trials.json"
    )
    p_par.add_argument("--trials", required=True, help="Path to trials.json")
    p_par.set_defaults(func=_cmd_pareto)

    args = parser.parse_args(argv)
    return int(args.func(args))


if __name__ == "__main__":
    sys.exit(main())
