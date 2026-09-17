#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""check-link-edges.py — CI gate T4 (boundary guard).

Fails if any link line in our build references a CLOSED-SET lib.
Usage: check-link-edges.py <src-dir> <closed-set.md>
Exit: 0 clean, 1 violations (listed), 2 usage/config error.
"""

import pathlib
import re
import sys


def closed_libs(md: str):
    libs = set()
    inside = False
    for line in md.splitlines():
        if line.startswith("## "):
            inside = "NVIDIA-closed" in line or "v1-critical" in line
            continue
        if inside:
            libs.update(re.findall(r"`(lib[a-zA-Z0-9_+-]+\.so)`", line))
    return libs


def link_flags(path: pathlib.Path):
    text = path.read_text(errors="replace")
    for m in re.finditer(r"(?m)^\s*(?:LIBS|EXTRA_LIBS|LDFLAGS)\s*[:?+]?=.*$", text):
        yield m.group(0)
    for m in re.finditer(r"-l(nv[a-z0-9_]+|gstnv[a-z0-9_]+)", text):
        yield m.group(0)


def main():
    if len(sys.argv) != 3:
        print("usage: check-link-edges.py <src-dir> <closed-set.md>", file=sys.stderr)
        return 2
    src, md = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])
    libs = closed_libs(md.read_text())
    if not libs:
        print("closed-set parse produced 0 libs — refusing to pass (config error)", file=sys.stderr)
        return 2
    ours = []  # our additive trees only (A0 scope)
    for sub in ("libs",):
        ours += (src / sub).rglob("Makefile")
        ours += (src / sub).rglob("*.cmake")
    bad = []
    for f in ours:
        for line in link_flags(f):
            for lib in libs:
                name = lib[3:-3]  # strip lib prefix and .so suffix
                if re.search(rf"-l{re.escape(name)}\b", line):
                    bad.append(f"{f}: {lib} <- {line.strip()[:100]}")
    if bad:
        print("BOUNDARY VIOLATION — closed-set link edges found:")
        print("\n".join(sorted(set(bad))))
        return 1
    print(f"boundary clean ({len(libs)} closed libs checked, {len(ours)} build files scanned)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
