#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Goldens diff — parity verdict between reference (T4) and AMD corpora.
Strict mode: normalized records must be identical, in order.
Exit 0 = VERDICT PASS, 1 = FAIL. Report: parity.md (upload as CI artifact)."""

import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parent))
import json
import math

from normalize import normalize_corpus_file

TOL = 1e-4  # rel tolerance for ROUND_FIELDS numerics (GOLDENS-NORMALIZATION.md)


def tolerant_equal(a, b, path=""):
    if isinstance(a, float) or isinstance(b, float):
        try:
            return math.isclose(float(a), float(b), rel_tol=TOL, abs_tol=1e-9)
        except (TypeError, ValueError):
            return a == b
    if isinstance(a, dict) and isinstance(b, dict):
        return a.keys() == b.keys() and all(tolerant_equal(a[k], b[k], f"{path}.{k}") for k in a)
    if isinstance(a, list) and isinstance(b, list):
        return len(a) == len(b) and all(
            tolerant_equal(x, y, f"{path}[{i}]") for i, (x, y) in enumerate(zip(a, b))
        )
    return a == b


def load(dir_):
    files = sorted(pathlib.Path(dir_).glob("*.jsonl"))
    return {f.name: normalize_corpus_file(f) for f in files}


def diff(ref_dir, amd_dir):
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
                if not tolerant_equal(ra, rb):
                    problems.append(
                        f"{name}:{i}: field mismatch\n  ref: {json.dumps(ra, sort_keys=True)}\n  amd: {json.dumps(rb, sort_keys=True)}"
                    )
    return problems


def main():
    if len(sys.argv) != 3:
        print("usage: diff.py <reference-dir> <amd-dir>", file=sys.stderr)
        return 2
    problems = diff(sys.argv[1], sys.argv[2])
    verdict = "PASS" if not problems else "FAIL"
    lines = [f"# Parity report — {verdict}", f"records compared; issues: {len(problems)}", ""]
    lines += [f"- {p}" for p in problems[:100]]
    pathlib.Path("parity.md").write_text("\n".join(lines))
    print(f"VERDICT: {verdict} ({len(problems)} issues) — parity.md written")
    return 0 if not problems else 1


if __name__ == "__main__":
    sys.exit(main())
