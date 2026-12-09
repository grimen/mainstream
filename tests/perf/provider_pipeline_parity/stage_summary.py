#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Summarize cumulative context costs without treating overlapping costs as wall time."""

import json
import re
import sys
from pathlib import Path

from run_comparison import effective_batch, sha256

STAGES = ("preproc", "preproc-wait", "provider", "metadata", "release")


def stage_costs(text, batch):
    rows = [
        dict((key, int(value)) for key, value in re.findall(r"([a-z-]+)=(\d+)", line))
        for line in text.splitlines()
        if line.startswith("mainstream-nvinfer-primary:")
    ]
    required = {"batch", "calls", "samples", "failures", *(name + "-us" for name in STAGES)}
    if not rows or any(
        not required <= row.keys()
        or row["batch"] != batch
        or row["failures"]
        or row["calls"] <= 0
        or not 0 < row["samples"] <= row["calls"] * batch
        for row in rows
    ):
        raise ValueError("missing, invalid or mismatched primary timing counters")
    samples, calls = sum(row["samples"] for row in rows), sum(row["calls"] for row in rows)
    return dict(
        contexts=len(rows),
        calls=calls,
        executed_samples=samples,
        inference_slot_fill=samples / (calls * batch),
        ms_per_sample={
            name: sum(row[name + "-us"] for row in rows) / samples / 1000 for name in STAGES
        },
        scope="Whole-process cumulative costs, including startup/discard/drain; concurrent costs overlap.",
    )


def main():
    root = Path(sys.argv[1]).resolve()
    data = json.loads((root / "final-comparison.json").read_text())
    rows = []
    for row in data["rows"]:
        if row["kind"] != "gpu":
            continue
        path = (root / row["evidence"]).with_suffix(".log")
        rows.append(
            dict(
                cell=row["cell"],
                run=row["run"],
                log_sha256=sha256(path),
                **stage_costs(path.read_text(), effective_batch(row["cell"])),
            )
        )
    print(json.dumps(rows, indent=2))


if __name__ == "__main__":
    main()
