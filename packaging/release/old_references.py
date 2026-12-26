#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Fix issue and pull request links in generated release notes.

Commits up to LAST_OLD_COMMIT were made in an earlier, private repository, so the
numbers in their titles belong to that repository. release-please links them to
the same number here, which is missing or something else. This script rewrites
those links: to the copied issue where there is one, else to plain "old N" text.
Lines for newer commits are not changed. Running it twice changes nothing.

Usage: old_references.py FILE...
"""

import re
import subprocess
import sys
from pathlib import Path

LAST_OLD_COMMIT = "603c312c08ebf687c4797dc898f43c051b06c898"
# Issues copied from the earlier repository: old number -> number here.
COPIED = {760: 5, 761: 6, 807: 7, 823: 8, 840: 9, 917: 10, 918: 11, 954: 12, 1214: 13}

LINK = re.compile(r"\[#(\d+)\]\((https://github\.com/[^/\s)]+/[^/\s)]+/issues/)\1\)")
COMMIT = re.compile(r"/commit/([0-9a-f]{40})\)")


def is_old_commit(sha):
    command = ["git", "merge-base", "--is-ancestor", sha, LAST_OLD_COMMIT]
    code = subprocess.run(command, cwd=Path(__file__).parent).returncode
    if code not in (0, 1):
        raise SystemExit(f"old_references.py: cannot place commit {sha}; is the history complete?")
    return code == 0


def rewrite(text, is_old=is_old_commit):
    def replace(match):
        number = int(match.group(1))
        if number in COPIED:
            # The link title keeps a second run from taking this for an old number.
            return f'[#{COPIED[number]}]({match.group(2)}{COPIED[number]} "old {number}")'
        return f"old {number}"

    lines = text.split("\n")
    for index, line in enumerate(lines):
        commit = COMMIT.search(line)
        if commit and LINK.search(line) and is_old(commit.group(1)):
            lines[index] = LINK.sub(replace, line)
    return "\n".join(lines)


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)
    for name in sys.argv[1:]:
        path = Path(name)
        path.write_text(rewrite(path.read_text()))


if __name__ == "__main__":
    main()
