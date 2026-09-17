#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""check-boundary.py — negative-build gate (PORTING-REBASE/referee).

Parses a negative-build log (repo built WITHOUT deepstream-binaries) and asserts
the failure set ⊆ CLOSED-SET.md (+ documented false-positive allowlist).
Usage: check-boundary.py <build.log> <closed-set.md> [allowlist]
"""

import pathlib
import re
import sys


def closed_syms(md):
    return set(re.findall(r"`(lib[a-zA-Z0-9_+-]+\.so)`", md))


def log_failures(log):
    fails = set()
    for m in re.finditer(r"cannot find -l([A-Za-z0-9_+-]+)", log):
        fails.add(f"lib{m.group(1)}.so")
    for m in re.finditer(r"cannot open shared object file.*?(lib[a-zA-Z0-9_+-]+\.so)", log):
        fails.add(m.group(1))
    for m in re.finditer(r"fatal error: ([a-zA-Z0-9_+/.-]+\.h): No such file", log):
        fails.add(m.group(1))
    return fails


def main():
    if len(sys.argv) < 3:
        print("usage: check-boundary.py <build.log> <closed-set.md> [allowlist]", file=sys.stderr)
        return 2
    log = pathlib.Path(sys.argv[1]).read_text(errors="replace")
    closed = closed_syms(pathlib.Path(sys.argv[2]).read_text())
    allow = set()
    if len(sys.argv) > 3:
        allow = set(
            x for x in pathlib.Path(sys.argv[3]).read_text().split() if x and not x.startswith("#")
        )
    fails = log_failures(log)
    unknown = fails - closed - allow
    if unknown:
        print("NEGATIVE-BUILD MISMATCH — failures outside the known boundary:")
        print("\n".join(sorted(unknown)))
        print("\nIf genuinely open-source (false positive), add to allowlist WITH a reason.")
        return 1
    print(
        f"boundary asserted: {len(fails)} failures, all within closed set ({len(closed)}) or allowlist ({len(allow)})"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
