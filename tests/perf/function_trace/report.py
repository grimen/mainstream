#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Symbolize function spans; emit self-time rankings and an optional Chrome timeline."""

import argparse
import collections
import json
import struct
import subprocess
import sys
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("traces", nargs="+", type=Path)
    parser.add_argument("--chrome", type=Path)
    parser.add_argument("--module-map", action="append", default=[], metavar="OLD=NEW")
    args = parser.parse_args()
    mappings = dict(item.split("=", 1) for item in args.module_map)
    spans, summaries, empty = [], [], []
    for path in args.traces:
        rows = [json.loads(line) for line in path.read_text().splitlines()]
        if not rows or rows[-1].get("type") != "summary":
            parser.error(f"{path}: missing final summary; trace is incomplete")
        summaries.append(rows[-1])
        recorded = [row for row in rows if row["type"] == "span"]
        if not recorded:
            empty.append(str(path))
        spans.extend(recorded)
    symbols = {}
    modules = collections.defaultdict(list)
    for row in spans:
        modules[row["module"]].append(row)
    for original, rows in modules.items():
        module = Path(mappings.get(original, original))
        if not original or not module.is_file():
            continue
        with module.open("rb") as stream:
            header = stream.read(18)
        if len(header) < 18 or header[:4] != b"\x7fELF":
            continue
        executable = struct.unpack("<H" if header[5] == 1 else ">H", header[16:18])[0] == 2
        addresses = sorted({row["address"] if executable else row["offset"] for row in rows})
        # Chunk to keep argv bounded even with large trace files.
        for start in range(0, len(addresses), 1000):
            chunk = addresses[start : start + 1000]
            result = subprocess.run(
                ["addr2line", "-f", "-C", "-e", str(module), *map(hex, chunk)],
                capture_output=True,
                text=True,
                check=True,
            )
            lines = result.stdout.splitlines()
            for i, address in enumerate(chunk):
                symbols[original, address] = " @ ".join(lines[2 * i : 2 * i + 2])
        for row in rows:
            row["symbol_address"] = row["address"] if executable else row["offset"]
    groups = {}
    timeline = []
    for row in spans:
        name = symbols.get((row["module"], row.get("symbol_address")), hex(row["offset"]))
        key = (row["module"], row["offset"])
        group = groups.setdefault(
            key,
            dict(
                module=row["module"],
                offset=row["offset"],
                function=name,
                calls=0,
                inclusive_ns=0,
                self_ns=0,
                max_ns=0,
            ),
        )
        group["calls"] += 1
        group["inclusive_ns"] += row["duration_ns"]
        group["self_ns"] += row["self_ns"]
        group["max_ns"] = max(group["max_ns"], row["duration_ns"])
        if args.chrome:
            timeline.append(
                dict(
                    name=name,
                    cat=row["module"],
                    ph="X",
                    pid=row["pid"],
                    tid=row["tid"],
                    ts=row["start_ns"] / 1000,
                    dur=row["duration_ns"] / 1000,
                    args=dict(depth=row["depth"], self_us=row["self_ns"] / 1000),
                )
            )
    capped = any(row["dropped"] or row["stack_overflow"] for row in summaries)
    # A process that ran instrumented code records spans. A trace without any usually means
    # the hooks never reached the recorder, so it is not evidence that nothing ran.
    incomplete = capped or bool(empty)
    print(
        json.dumps(
            dict(
                incomplete=incomplete,
                empty_traces=empty,
                summaries=summaries,
                functions=sorted(groups.values(), key=lambda row: row["self_ns"], reverse=True),
            ),
            indent=2,
        )
    )
    if capped:
        print(
            "Trace was capped or exceeded stack capacity; rankings cover retained spans only.",
            file=sys.stderr,
        )
    if empty:
        print(
            "No spans recorded in: " + ", ".join(empty) + ". If instrumented plugins or modules "
            "were loaded into a host built without tracing (gst-launch-1.0, python), their hooks "
            "did not reach the recorder; rerun with LD_PRELOAD set to "
            "libmainstream_function_trace.so. See docs/dev-function-tracing.md.",
            file=sys.stderr,
        )
    if args.chrome:
        args.chrome.write_text(json.dumps(dict(traceEvents=timeline, displayTimeUnit="ms")) + "\n")


if __name__ == "__main__":
    main()
