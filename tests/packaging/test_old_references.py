#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "packaging/release"))
from old_references import rewrite  # noqa: E402

REPO = "https://github.com/grimen/mainstream"
OLD, NEW = "a" * 40, "b" * 40


def link(number):
    return f"[#{number}]({REPO}/issues/{number})"


def entry(text, sha):
    return f"* {text} ([{sha[:7]}]({REPO}/commit/{sha}))"


def fix(text):
    return rewrite(text, is_old=lambda sha: sha == OLD)


def main():
    line = f"port {link(960)} diagrams ({link(1261)})"
    assert fix(entry(line, OLD)) == entry("port old 960 diagrams (old 1261)", OLD)
    # A copied issue links to its number here, and a second run leaves that alone.
    copied = entry(f'camera ([#5]({REPO}/issues/5 "old 760"))', OLD)
    assert fix(entry(f"camera ({link(760)})", OLD)) == copied
    assert fix(copied) == copied
    # Newer commits use this repository's numbers.
    assert fix(entry(f"fix ({link(17)})", NEW)) == entry(f"fix ({link(17)})", NEW)
    # Text outside changelog entries, and the final newline, stay as they are.
    other = f"## 0.1.0\n\nSee {link(960)}.\n"
    assert fix(other) == other

    workflow = (ROOT / ".github/workflows/release-please.yml").read_text()
    assert "packaging/release/old_references.py docs/RELEASES.md" in workflow
    print("PASS: old issue and pull request numbers in release notes")


if __name__ == "__main__":
    main()
