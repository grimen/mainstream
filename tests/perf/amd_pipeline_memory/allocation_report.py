#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Summarize measured allocation growth; resolve optional PCs using process maps only.

Input is the API log of the resource observer built with live-allocation
stacks, for example on the GPU host:

    cc -std=c11 -O2 -g -shared -fPIC -DMAINSTREAM_PERF_NO_SURFACE=1 \
       -DMAINSTREAM_PERF_GST_POOL=1 -DMAINSTREAM_PERF_ALLOCATION_STACKS=1 \
       tests/perf/ds_parity/resource_observer.c \
       $(pkg-config --cflags --libs gstreamer-1.0) -ldl -pthread -o observer.so

Pass observer.so to the provider/pipeline resource controller with
--resource-observer, then:

    allocation_report.py --api-log resource.api.PID.jsonl \
        --evidence resource.json --output allocation-report.json

The report reconciles every snapshot's detailed allocations with the observer
counters and lists changes per size and stack. It never declares memory
bounded by itself; FPS from instrumented runs is not a throughput result.
"""

import argparse
import hashlib
import json
import statistics
from bisect import bisect_right
from collections import Counter
from pathlib import Path


def stack_resolver(row):
    mappings = []
    for line in row.get("process_maps", []):
        fields = line.split(maxsplit=5)
        if len(fields) < 5:
            raise ValueError("malformed process mapping")
        low, high = (int(value, 16) for value in fields[0].split("-"))
        mappings.append(
            (low, high, int(fields[2], 16), fields[5].strip() if len(fields) == 6 else None)
        )
    mappings.sort()
    starts = [m[0] for m in mappings]
    cache = {}

    def resolve(address):
        if address in cache:
            return cache[address]
        pc = int(address, 16)
        # A saved return PC points just beyond its call instruction.
        index = bisect_right(starts, max(0, pc - 1)) - 1
        mapping = mappings[index] if index >= 0 and pc - 1 < mappings[index][1] else None
        if mapping is None or mapping[3] is None or not mapping[3].startswith("/"):
            result = (None, address)
        else:
            low, _, offset, module = mapping
            result = (module, hex(pc - low + offset))
        cache[address] = result
        return result

    return resolve


def snapshot(row):
    allocations = row["device_allocations"]
    count = row["counts"]["hip_device"]
    if len(allocations) != count["live"] or sum(a["bytes"] for a in allocations) != count["units"]:
        raise ValueError("allocation detail does not match live counters")
    if any("allocation_id" in a or "state" in a for a in allocations):
        if any(
            not isinstance(a.get("allocation_id"), int)
            or isinstance(a["allocation_id"], bool)
            or a["allocation_id"] <= 0
            or a.get("state") not in ("active", "releasing")
            for a in allocations
        ):
            raise ValueError("invalid allocation generation or state")
        if len({a["allocation_id"] for a in allocations}) != len(allocations):
            raise ValueError("duplicate allocation generation")
        active = [a for a in allocations if a["state"] == "active"]
        if len({a["address"] for a in active}) != len(active):
            raise ValueError("duplicate active allocation address")
    elif len({a["address"] for a in allocations}) != len(allocations):
        raise ValueError("duplicate live allocation address")
    sites = Counter()
    complete = row.get("process_maps_complete") is True
    resolve = stack_resolver(row)
    for allocation in allocations:
        if allocation["bytes"] < 0:
            raise ValueError("negative allocation size")
        stack = tuple(resolve(address) for address in allocation["stack"])
        complete &= bool(stack) and all(frame[0] is not None for frame in stack)
        sites[(allocation["bytes"], stack)] += 1
    return sites, complete


def summarize(rows, pid, start, end):
    if end <= start or not rows or any(row["pid"] != pid for row in rows):
        raise ValueError("missing samples, wrong PID, or invalid window")
    if any(b["monotonic_us"] <= a["monotonic_us"] for a, b in zip(rows, rows[1:])):
        raise ValueError("timestamps are not strictly increasing")
    if any(
        row.get(key, 0)
        for row in rows
        for key in ("overflows", "untracked_releases", "resolution_failures", "binding_overflows")
    ):
        raise ValueError("observer accounting errors")
    measured = [row for row in rows if start <= row["monotonic_us"] < end and not row["final"]]
    times = [start, *(row["monotonic_us"] for row in measured), end]
    if not measured or max(b - a for a, b in zip(times, times[1:])) > 1500000:
        raise ValueError("incomplete one-second sample coverage")
    first, last = (row["counts"]["hip_device"] for row in (measured[0], measured[-1]))
    delta = last["live"] - first["live"]
    byte_delta = last["units"] - first["units"]
    report = {
        "pid": pid,
        "start_us": start,
        "end_us": end,
        "samples": len(measured),
        "live_first": first["live"],
        "live_last": last["live"],
        "live_delta": delta,
        "live_peak": max(row["counts"]["hip_device"]["live"] for row in measured),
        "bytes_first": first["units"],
        "bytes_last": last["units"],
        "bytes_delta": byte_delta,
        "bytes_peak": max(row["counts"]["hip_device"]["units"] for row in measured),
        "bytes_per_net_allocation": byte_delta / delta if delta else None,
        "attribution": "unmeasured",
        "streaming_bound": "not_established_by_this_report",
        "bins": [],
    }
    for i in range(9):
        low, high = start + (end - start) * i / 9, start + (end - start) * (i + 1) / 9
        batch = [r["counts"]["hip_device"] for r in measured if low <= r["monotonic_us"] < high]
        if batch:
            report["bins"].append(
                {
                    "start_seconds": (low - start) / 1e6,
                    "end_seconds": (high - start) / 1e6,
                    "samples": len(batch),
                    "live_median": statistics.median(r["live"] for r in batch),
                    "live_min": min(r["live"] for r in batch),
                    "live_max": max(r["live"] for r in batch),
                    "bytes_median": statistics.median(r["units"] for r in batch),
                    "bytes_min": min(r["units"] for r in batch),
                    "bytes_max": max(r["units"] for r in batch),
                }
            )
    if all("device_allocations" in row for row in measured):
        snapshots = [snapshot(row) for row in measured]
        before, after = snapshots[0][0], snapshots[-1][0]
        peaks = Counter()
        for sites, _ in snapshots:
            peaks |= sites
        report["attribution"] = "measured" if all(s[1] for s in snapshots) else "partial"
        report["sites"] = [
            {
                "allocation_bytes": size,
                "stack": [{"module": module, "offset": offset} for module, offset in stack],
                "live_first": before[key],
                "live_last": after[key],
                "live_delta": after[key] - before[key],
                "live_peak": peaks[key],
                "bytes_delta": size * (after[key] - before[key]),
            }
            for key in sorted(peaks, key=repr)
            for size, stack in [key]
        ]
    elif any("device_allocations" in row for row in measured):
        raise ValueError("allocation detail is missing from some samples")
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--api-log", type=Path, required=True)
    parser.add_argument("--evidence", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    evidence = json.loads(args.evidence.read_text())
    raw = args.api_log.read_bytes()
    digest = hashlib.sha256(raw).hexdigest()
    if digest != evidence["api_counters_file"]["sha256"]:
        raise SystemExit("API log digest differs from recorded run")
    result = evidence["result"]
    report = summarize(
        [json.loads(line) for line in raw.splitlines()],
        evidence["process_pid"],
        result["measurement_started_us"],
        result["measurement_ended_us"],
    )
    report["api_sha256"] = digest
    report["evidence_sha256"] = hashlib.sha256(args.evidence.read_bytes()).hexdigest()
    report["binary_sha256"] = evidence["binary_sha256"]
    report["assets_sha256"] = evidence["assets_sha256"]
    args.output.write_text(json.dumps(report, indent=2) + "\n")


if __name__ == "__main__":
    main()
