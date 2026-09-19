#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Goldens normalization — A6 harness core.
Rules: docs/research/GOLDENS-NORMALIZATION.md (field table, frozen).
Strip: timestampNs, signature. Round allowlist lives in ROUND_FIELDS and is
applied by the comparator (diff.py), not by rounding here — independent
rounding is not a tolerance comparison (boundary straddle).
Anything else MUST be bit-exact — normalization creep = integrity violation.
"""

import json
import sys

STRIP_FIELDS = {"timestampNs", "signature", "ntpTimestamp"}
ROUND_FIELDS = {"confidence", "bbox", "coordinates", "region"}


def normalize_record(rec):
    """Strip nondeterministic fields (frozen rules); canonical for reporting."""
    if isinstance(rec, dict):
        out = {}
        for k, v in rec.items():
            if k in STRIP_FIELDS:
                continue
            out[k] = normalize_record(v) if isinstance(v, (dict, list)) else v
        return out
    if isinstance(rec, list):
        return [normalize_record(x) for x in rec]
    return rec


def normalize_corpus_file(path):
    """Returns STRIPPED records (dicts, raw numerics) — comparison input."""
    with open(path, encoding="utf-8") as f:
        return [normalize_record(json.loads(line)) for line in f if line.strip()]


if __name__ == "__main__":
    for p in sys.argv[1:]:
        for i, rec_ in enumerate(normalize_corpus_file(p)):
            print(f"{p}:{i}\t{json.dumps(rec_, sort_keys=True)}")
