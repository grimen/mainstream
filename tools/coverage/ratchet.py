#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Fail when line coverage drops in any area; see tools/coverage/README.md."""

from __future__ import annotations

import argparse
import json
import math
import sys
import xml.etree.ElementTree as ET
from collections import defaultdict
from pathlib import Path


def area(path: str) -> str | None:
    """The area a source file is judged in, or None when it is not judged."""
    parts = path.replace("\\", "/").lstrip("./").split("/")
    if len(parts) < 3 or parts[0] != "src":
        return None
    if parts[1] in ("bindings", "service-maker"):
        return f"src/{parts[1]}"
    if parts[1] != "libs":
        return None
    if parts[2] == "gstelements" and len(parts) > 4:
        return f"src/libs/gstelements/{parts[3]}"
    if len(parts) < 4:
        return None
    return f"src/libs/{parts[2]}"


def measure(xml: Path) -> dict[str, float]:
    """Percent of instrumented lines covered, per area."""
    counts: dict[str, list[int]] = defaultdict(lambda: [0, 0])
    for cls in ET.parse(xml).getroot().iter("class"):
        name = area(cls.get("filename", ""))
        if name is None:
            continue
        # Lines also appear under <methods>; count each once, from <lines>.
        lines = cls.find("lines")
        for line in lines.iter("line") if lines is not None else ():
            counts[name][1] += 1
            counts[name][0] += int(line.get("hits", "0")) > 0
    return {name: 100.0 * hit / total for name, (hit, total) in counts.items() if total}


def floor2(value: float) -> float:
    return math.floor(value * 100 + 1e-9) / 100


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--xml", type=Path, required=True, help="gcovr Cobertura XML report")
    ap.add_argument("--baseline", type=Path, required=True, help="tests/coverage/baseline.json")
    ap.add_argument("--tolerance", type=float, default=0.25, help="allowed drop, in points")
    ap.add_argument("--update", action="store_true", help="raise the baseline from the report")
    ap.add_argument("--allow-lower", action="store_true", help="with --update, also lower areas")
    args = ap.parse_args(argv)

    current = measure(args.xml)
    stored = json.loads(args.baseline.read_text()) if args.baseline.exists() else {}
    baseline: dict[str, float] = stored.get("areas", {})

    failed = False
    for name in sorted(set(baseline) | set(current)):
        base, now = baseline.get(name), current.get(name)
        if base is None:
            verdict = "new"
        elif now is None:
            verdict, failed = "MISSING", True
        elif now < base - args.tolerance:
            verdict, failed = "DROPPED", True
        elif floor2(now) > base:
            verdict = "raised"
        else:
            verdict = "ok"
        shown = lambda v: "-" if v is None else f"{v:6.2f}"  # noqa: E731
        print(f"{verdict:8s} {name:48s} baseline {shown(base)}  now {shown(now)}")

    if args.update:
        areas = dict(baseline)
        for name, value in current.items():
            value = floor2(value)
            if name not in areas or value > areas[name] or args.allow_lower:
                areas[name] = value
        stored["areas"] = dict(sorted(areas.items()))
        args.baseline.write_text(json.dumps(stored, indent=1) + "\n")
        print(f"wrote {args.baseline}")
        return 0
    if failed:
        print(
            "coverage dropped; add tests, or lower the baseline with --update --allow-lower and say why"
        )
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
