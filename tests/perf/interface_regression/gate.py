#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Strict per-interface mean latency regression decisions."""

import argparse
import hashlib
import json
import math
from decimal import Decimal
from pathlib import Path

from evidence import audit_record, verify_source_snapshot
from inventory import generate


def classify(baseline, candidate):
    if any(
        type(x) not in (int, float) or not math.isfinite(x) or x <= 0 for x in (baseline, candidate)
    ):
        raise ValueError("latencies must be finite and positive")
    # Compare JSON decimal values without ratio rounding or float overflow.
    baseline, candidate = Decimal(str(baseline)), Decimal(str(candidate))
    if candidate * 100 >= baseline * 110:
        return "fail"
    if candidate * 100 >= baseline * 105:
        return "warn"
    return "pass"


def output_difference(reference, candidate):
    """Report how the optional output digests relate; never a decision input.

    NVIDIA's output is not a correctness oracle (AGENTS.md rule 6). Each
    client's own asserts, derived from the public headers, decide validity.
    """
    digests = [
        {s.get("check_digest") for s in side.get("samples", [])} - {None}
        for side in (reference, candidate)
    ]
    if not any(digests):
        return "not compared"
    if any(len(d) > 1 for d in digests):
        return "varies between repetitions"
    return "same" if digests[0] == digests[1] else "differs"


def describe(row):
    """One decision line; noise and output differences stay visible."""
    words = [row["status"].upper(), row["interface"]]
    if "slowdown_percent" in row:
        words.append(f"{row['slowdown_percent']:.2f}%")
    else:
        words.append("unmeasured" if row["status"] == "unmeasured" else "no-timing")
    if row.get("noisy"):
        words.append("noisy")
    if row.get("output_difference") not in (None, "same", "not compared"):
        words.append("output " + row["output_difference"] + " (reported only)")
    return " ".join(words)


def required_interfaces(inventory, only):
    """CPU interfaces the gate decides on: all of them, or a named focus set."""
    cpu = {r["id"] for r in inventory["interfaces"] if r["scope"] == "cpu"}
    unknown = set(only) - cpu
    if unknown:
        raise ValueError("not a CPU inventory interface: " + ", ".join(sorted(unknown)))
    return set(only) or cpu


def no_reference_interfaces(inventory):
    """CPU interfaces without a valid NVIDIA reference, kept visible with why."""
    return [
        dict(interface=r["id"], reason=r["reason"])
        for r in inventory["interfaces"]
        if r["scope"] == "no_reference"
    ]


def compare(baseline, candidate, required):
    for key in ("schema", "host", "controls", "workloads"):
        if baseline.get(key) != candidate.get(key) or not baseline.get(key):
            raise ValueError(f"incomparable {key}")
    rows = []
    for interface in sorted(required):
        left, right = (
            baseline.get("interfaces", {}).get(interface),
            candidate.get("interfaces", {}).get(interface),
        )
        if not left or not right:
            # Required-ness comes from the public-header inventory only.
            rows.append(dict(interface=interface, status="unmeasured"))
            continue
        invalid = []
        for label, value in (("reference", left), ("candidate", right)):
            if (
                value.get("valid") is not True
                or value.get("repetitions", 0) < 11
                or value.get("calls", 0) < 100
            ):
                invalid.append(
                    label + ": insufficient valid observations " + str(value.get("errors", []))
                )
        if invalid:
            rows.append(
                dict(
                    interface=interface,
                    status="error" if right.get("errors") and not left.get("errors") else "invalid",
                    reasons=invalid,
                )
            )
            continue
        if any(s.get("serial") is True for row in (left, right) for s in row.get("samples", [])):
            # Serial clients subtract their own clock-pair calibration
            # (timer_overhead_ns). The ratio is only fair when both sides
            # removed about the same cost, so a missing calibration or one
            # that differs by 10% or more makes the row invalid.
            calibrations = [
                [s.get("timer_overhead_ns") for s in row.get("samples", [])]
                for row in (left, right)
            ]
            valid_timers = all(
                values
                and all(type(v) in (int, float) and math.isfinite(v) and v > 0 for v in values)
                for values in calibrations
            )
            means = [sum(v) / len(v) for v in calibrations] if valid_timers else []
            if not means or max(means) / min(means) >= 1.10:
                rows.append(
                    dict(
                        interface=interface,
                        status="invalid",
                        reasons=["serial timer calibration differs or is missing"],
                    )
                )
                continue
        a, b = left["mean_ns"], right["mean_ns"]
        try:
            decision = classify(a, b)
        except ValueError as exc:
            rows.append(dict(interface=interface, status="invalid", reasons=[str(exc)]))
            continue
        rows.append(
            dict(
                interface=interface,
                status=decision,
                output_difference=output_difference(left, right),
                baseline_mean_ns=a,
                candidate_mean_ns=b,
                slowdown_percent=100 * (b - a) / a,
                reference_cv=left.get("coefficient_of_variation"),
                candidate_cv=right.get("coefficient_of_variation"),
                noisy=any(
                    isinstance(cv, (int, float)) and cv > 0.05
                    for cv in (
                        left.get("coefficient_of_variation"),
                        right.get("coefficient_of_variation"),
                    )
                ),
            )
        )
    incomplete = (
        any(row["status"] in ("unmeasured", "invalid", "error") for row in rows) or not rows
    )
    return dict(
        coverage_complete=not incomplete,
        output_differences=[
            r["interface"]
            for r in rows
            if r.get("output_difference") not in (None, "same", "not compared")
        ],
        noisy_decisions=[r["interface"] for r in rows if r.get("noisy")],
        status="fail"
        if any(r["status"] in ("fail", "error") for r in rows)
        else "incomplete"
        if incomplete
        else "warn"
        if any(r["status"] == "warn" for r in rows)
        else "pass",
        interfaces=rows,
    )


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument("baseline", type=Path)
    p.add_argument("candidate", type=Path)
    p.add_argument("--inventory", required=True, type=Path)
    p.add_argument("--output", required=True, type=Path)
    p.add_argument(
        "--only",
        action="append",
        default=[],
        help="decide only this CPU interface (repeatable); the report records the selection",
    )
    p.add_argument("--scope", help="free-text description of a focused selection")
    args = p.parse_args()
    if args.scope and not args.only:
        p.error("--scope describes a focused run; give --only")
    inventory = json.loads(args.inventory.read_text())
    if inventory != generate():
        p.error("inventory is stale; regenerate from current public contracts")
    try:
        required = required_interfaces(inventory, args.only)
    except ValueError as exc:
        p.error(str(exc))
    try:
        baseline = audit_record(args.baseline, "NVIDIA DeepStream 9.1")
        candidate = audit_record(args.candidate, "MainStream")
        verify_source_snapshot(candidate, Path(__file__).resolve().parents[3])
    except (ValueError, OSError) as exc:
        p.error(str(exc))
    inventory_hash = hashlib.sha256(args.inventory.read_bytes()).hexdigest()
    if any(
        record["workloads"].get("inventory.json") != inventory_hash
        for record in (baseline, candidate)
    ):
        p.error("collection inventory differs from the requested inventory")
    result = compare(baseline, candidate, required)
    result["source_verified"] = True
    result["no_reference"] = no_reference_interfaces(inventory)
    if args.only:
        # A focused decision is never full-inventory acceptance.
        result["selection"] = sorted(required)
        if args.scope:
            result["scope"] = args.scope
    result["evidence"] = dict(
        baseline_sha256=hashlib.sha256(args.baseline.read_bytes()).hexdigest(),
        candidate_sha256=hashlib.sha256(args.candidate.read_bytes()).hexdigest(),
        inventory_sha256=inventory_hash,
    )
    args.output.write_text(json.dumps(result, indent=2) + "\n")
    for row in result["interfaces"]:
        if (
            row["status"] != "pass"
            or row.get("noisy")
            or row["interface"] in result["output_differences"]
        ):
            print(describe(row))
    print(
        f"{len(result['noisy_decisions'])} decisions noisy (CV > 5%, thresholds unchanged); "
        f"{len(result['output_differences'])} output differences reported, not gated"
    )
    for row in result["no_reference"]:
        print("NO-REFERENCE", row["interface"], "-", row["reason"])
    raise SystemExit(
        2 if result["status"] == "incomplete" else 1 if result["status"] == "fail" else 0
    )


if __name__ == "__main__":
    main()
