#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Goldens diff — parity verdict between reference (T4) and AMD corpora.

Strict mode: stripped records must match; ROUND_FIELDS (confidence/bbox/
coordinates/region) compare with relative float tolerance; everything else
is bit-exact (TEST-ABI-SPEC §5, GOLDENS-NORMALIZATION.md).

Exit 0 = VERDICT PASS, 1 = FAIL, 2 = usage / deferred mode.
"""

from __future__ import annotations

import argparse
import json
import math
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parent))
from normalize import ROUND_FIELDS, normalize_corpus_file  # noqa: E402

DEFAULT_TOL = 1e-4


def _leaf_field(path: str) -> str:
    """Last named component of a path like '.objects[0].bbox[2]' → 'bbox'."""
    parts = []
    for p in path.replace("[", ".").replace("]", "").split("."):
        if p and not p.isdigit():
            parts.append(p)
    return parts[-1] if parts else ""


def _is_number(v) -> bool:
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def tolerant_equal(a, b, path="", rel_tol=DEFAULT_TOL):
    """Return (ok, mismatch_path). Tolerance only for ROUND_FIELDS leaves."""
    if isinstance(a, dict) and isinstance(b, dict):
        if a.keys() != b.keys():
            return False, path or "."
        for k in a:
            ok, p = tolerant_equal(a[k], b[k], f"{path}.{k}", rel_tol)
            if not ok:
                return False, p
        return True, path
    if isinstance(a, list) and isinstance(b, list):
        if len(a) != len(b):
            return False, path
        for i, (x, y) in enumerate(zip(a, b)):
            ok, p = tolerant_equal(x, y, f"{path}[{i}]", rel_tol)
            if not ok:
                return False, p
        return True, path
    name = _leaf_field(path)
    if _is_number(a) and _is_number(b):
        if name in ROUND_FIELDS:
            try:
                ok = math.isclose(float(a), float(b), rel_tol=rel_tol, abs_tol=1e-9)
            except (TypeError, ValueError):
                ok = a == b
            return ok, path
        # bit-exact, including int-vs-float (frameId 0 vs 0.0 is a mismatch)
        return a == b and type(a) is type(b), path
    return a == b, path


def load(dir_):
    files = sorted(pathlib.Path(dir_).glob("*.jsonl"))
    return {f.name: normalize_corpus_file(f) for f in files}


def _brief(v):
    s = json.dumps(v, sort_keys=True)
    return s if len(s) < 200 else s[:197] + "..."


def diff(ref_dir, amd_dir, rel_tol=DEFAULT_TOL):
    ref, amd = load(ref_dir), load(amd_dir)
    problems = []
    for name in sorted(set(ref) | set(amd)):
        if name not in ref:
            problems.append(f"missing in reference: {name}")
        elif name not in amd:
            problems.append(f"missing in amd: {name}")
        else:
            a, b = ref[name], amd[name]
            if len(a) != len(b):
                problems.append(f"{name}: record count {len(a)} vs {len(b)}")
            for i, (ra, rb) in enumerate(zip(a, b)):
                ok, path = tolerant_equal(ra, rb, path="", rel_tol=rel_tol)
                if not ok:
                    field = path.lstrip(".") or "(record)"
                    problems.append(
                        f"{name}:{i}: {field}\n  ref: {_brief(_at(ra, path))}\n"
                        f"  amd: {_brief(_at(rb, path))}"
                    )
    return problems


def _at(rec, path: str):
    cur = rec
    token = ""
    for ch in path:
        if ch == ".":
            if token:
                cur = cur[token] if isinstance(cur, dict) else cur
                token = ""
            continue
        if ch == "[":
            if token:
                cur = cur[token] if isinstance(cur, dict) else cur
                token = ""
            continue
        if ch == "]":
            try:
                cur = cur[int(token)]
            except (ValueError, TypeError, IndexError, KeyError):
                return rec
            token = ""
            continue
        token += ch
    if token and isinstance(cur, dict):
        return cur.get(token, rec)
    return cur


def main(argv=None) -> int:
    p = argparse.ArgumentParser(prog="diff.py")
    p.add_argument("reference_dir")
    p.add_argument("amd_dir")
    p.add_argument("--mode", choices=("strict", "statistical"), default="strict")
    p.add_argument("--float-tol", type=float, default=DEFAULT_TOL)
    p.add_argument("--report", default="parity.md")
    args = p.parse_args(argv)

    if args.mode == "statistical":
        print("statistical mode deferred (#7 — NVIDIA/T4 goldens on RTX 3090)", file=sys.stderr)
        return 2

    problems = diff(args.reference_dir, args.amd_dir, rel_tol=args.float_tol)
    verdict = "PASS" if not problems else "FAIL"
    lines = [
        f"# Parity report — {verdict}",
        f"VERDICT: {verdict}",
        f"records compared; issues: {len(problems)}",
        "",
    ]
    lines += [f"- {pr}" for pr in problems[:100]]
    pathlib.Path(args.report).write_text("\n".join(lines) + "\n")
    print(f"VERDICT: {verdict} ({len(problems)} issues) — {args.report} written")
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main())
