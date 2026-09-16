#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Goldens normalization — A6 harness core.
Rules: docs/research/GOLDENS-NORMALIZATION.md (field table, frozen).
Strip: timestampNs, signature. Round: confidence/bbox/coordinates (1e-4 rel).
Anything else MUST be bit-exact — normalization creep = integrity violation."""
import json, math, sys

STRIP_FIELDS = {"timestampNs", "signature", "ntpTimestamp"}
ROUND_FIELDS = {"confidence", "bbox", "coordinates", "region"}

def _round(v, tol=1e-4):
    if isinstance(v, float):
        if v == 0 or not math.isfinite(v):
            return 0.0 if v == 0 else v
        mag = math.floor(math.log10(abs(v)))
        return round(v, max(0, 4 - 1 - mag))
    if isinstance(v, list):
        return [_round(x, tol) for x in v]
    return v

def normalize_record(rec):
    """Strip nondeterministic fields (frozen rules); canonical for reporting.
    NOTE: float tolerance is applied by the COMPARATOR, not by rounding here —
    independent rounding is not a tolerance comparison (boundary straddle)."""
    if isinstance(rec, dict):
        out = {}
        for k, v in rec.items():
            if k in STRIP_FIELDS:
                continue
            # numerics pass through RAW — tolerance belongs to the comparator
            out[k] = normalize_record(v) if isinstance(v, (dict, list)) else v
        return out
    if isinstance(rec, list):
        return [normalize_record(x) for x in rec]
    return rec

def normalize_corpus_file(path):
    """Returns STRIPPED records (dicts, raw numerics) — comparison input."""
    with open(path, encoding="utf-8") as f:
        return [normalize_record(json.loads(l)) for l in f if l.strip()]

if __name__ == "__main__":
    from diff import render   # display uses rounded view
    for p in sys.argv[1:]:
        for i, rec_ in enumerate(normalize_corpus_file(p)):
            print(f"{p}:{i}\t{json.dumps(rec_, sort_keys=True)}")
