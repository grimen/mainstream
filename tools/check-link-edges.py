#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""check-link-edges.py — CI gate T4 (boundary guard).

Fails if any link line in our build references a CLOSED-SET lib.
Usage: check-link-edges.py <src-dir> <closed-set.md> [--build-dir <cmake-build>]

Source scan: Makefiles under src/libs (A0 scope) plus every CMakeLists.txt and
*.cmake of the native CMake tree (src/CMakeLists.txt and the directories it
adds). With --build-dir, the generated link commands (build.ninja
LINK_LIBRARIES or Makefile-generator link.txt) are checked too: a closed-set
library name may only be linked as a file built inside that build tree.
Decision record: docs/research/contracts/DECISION-ABI-ORACLE-BOUNDARY.md.
Exit: 0 clean, 1 violations (listed), 2 usage/config error (including an
empty scan, which is never evidence of a clean boundary).
"""

import argparse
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


def cmake_lines(path: pathlib.Path):
    """Non-comment lines of a CMake file (comments may name what we replace)."""
    for line in path.read_text(errors="replace").splitlines():
        code = re.sub(r"#.*$", "", line).strip()
        if code:
            yield code


def cmake_tree(src: pathlib.Path):
    """CMake files of the native tree: src/CMakeLists.txt plus everything under
    the directories its literal add_subdirectory() calls name."""
    root = src / "CMakeLists.txt"
    if not root.is_file():
        return []
    files = {root}
    for code in cmake_lines(root):
        m = re.match(r"add_subdirectory\(\s*\"?([^\s\")$]+)", code)
        if not m:
            continue
        sub = (src / m.group(1)).resolve()
        if sub.is_dir():
            files.update(sub.rglob("CMakeLists.txt"))
            files.update(sub.rglob("*.cmake"))
    return sorted(files)


def closed_name_hits(text: str, libs):
    for lib in libs:
        name = lib[3:-3]  # strip lib prefix and .so suffix
        if re.search(rf"(?<![\w-])-l{re.escape(name)}\b", text) or re.search(
            rf"(?<![\w]){re.escape(lib)}", text
        ):
            yield lib


def cache_dir(build: pathlib.Path):
    cache = build / "CMakeCache.txt"
    if cache.is_file():
        m = re.search(r"(?m)^CMAKE_CACHEFILE_DIR:INTERNAL=(.*)$", cache.read_text(errors="replace"))
        if m:
            return m.group(1).strip()
    return None


def link_commands(build: pathlib.Path):
    ninja = build / "build.ninja"
    if ninja.is_file():
        for m in re.finditer(r"(?m)^\s*LINK_LIBRARIES\s*=(.*)$", ninja.read_text(errors="replace")):
            yield ninja, m.group(1)
    for link in build.rglob("link.txt"):
        yield link, link.read_text(errors="replace")


def build_violations(build: pathlib.Path, libs):
    """(violations, commands checked) for the generated link commands."""
    roots = {str(build.resolve())}
    recorded = cache_dir(build)
    if recorded:
        roots.add(recorded.rstrip("/"))
    names = {lib[3:-3]: lib for lib in libs}
    bad, count = [], 0
    for where, command in link_commands(build):
        count += 1
        for token in command.split():
            if token.startswith("-l") and token[2:] in names:
                bad.append(f"{where}: {names[token[2:]]} <- {token} (search-path link)")
                continue
            base = re.sub(r"\.so(\.[0-9]+)*$", ".so", token.rsplit("/", 1)[-1])
            stem = re.sub(r"\.(so|a)$", "", base)
            if not stem.startswith("lib") or stem[3:] not in names:
                continue
            inside = not token.startswith("/") or any(
                token == r or token.startswith(r + "/") for r in roots
            )
            if not inside:
                bad.append(f"{where}: {names[stem[3:]]} <- {token} (outside the build tree)")
    return bad, count


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("src", type=pathlib.Path)
    ap.add_argument("closed_set", type=pathlib.Path)
    ap.add_argument("--build-dir", type=pathlib.Path)
    a = ap.parse_args()
    libs = closed_libs(a.closed_set.read_text())
    if not libs:
        print("closed-set parse produced 0 libs — refusing to pass (config error)", file=sys.stderr)
        return 2
    makefiles = list((a.src / "libs").rglob("Makefile"))  # our additive trees only (A0 scope)
    cmake = cmake_tree(a.src)
    bad = []
    for f in makefiles:
        for line in link_flags(f):
            for lib in libs:
                name = lib[3:-3]
                if re.search(rf"-l{re.escape(name)}\b", line):
                    bad.append(f"{f}: {lib} <- {line.strip()[:100]}")
    for f in cmake:
        for code in cmake_lines(f):
            for lib in closed_name_hits(code, libs):
                bad.append(f"{f}: {lib} <- {code[:100]}")
    scanned = len(makefiles) + len(cmake)
    if scanned == 0:
        print("scanned 0 build files — refusing to pass (config error)", file=sys.stderr)
        return 2
    summary = f"{scanned} build files scanned"
    if a.build_dir:
        found, commands = build_violations(a.build_dir, libs)
        if commands == 0:
            print(f"{a.build_dir}: no generated link commands — refusing to pass", file=sys.stderr)
            return 2
        bad += found
        summary += f", {commands} link commands checked"
    if bad:
        print("BOUNDARY VIOLATION — closed-set link edges found:")
        print("\n".join(sorted(set(bad))))
        return 1
    print(f"boundary clean ({len(libs)} closed libs checked, {summary})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
