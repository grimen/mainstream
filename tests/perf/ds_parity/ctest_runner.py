#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Expose the harness unittest suite to CTest one test at a time.

`--list` prints every test id; with an id it runs that test and exits 0 on
success, 1 on failure and 77 when the test was skipped, so a missing compiler
or development header shows up in CTest as skipped instead of passed.
A leading `--dir PATH` runs another harness directory's suite the same way.
"""

import sys
import unittest
from pathlib import Path

HARNESS = Path(__file__).resolve().parent
SKIPPED = 77


def test_ids(suite):
    for item in suite:
        if isinstance(item, unittest.TestSuite):
            yield from test_ids(item)
        else:
            yield item.id()


def main():
    global HARNESS
    if len(sys.argv) > 2 and sys.argv[1] == "--dir":
        HARNESS = Path(sys.argv[2]).resolve()
        del sys.argv[1:3]
    sys.path.insert(0, str(HARNESS))
    if len(sys.argv) != 2:
        raise SystemExit(f"usage: {sys.argv[0]} --list | TEST_ID")
    if sys.argv[1] == "--list":
        print("\n".join(sorted(test_ids(unittest.defaultTestLoader.discover(str(HARNESS))))))
        return
    suite = unittest.defaultTestLoader.loadTestsFromName(sys.argv[1])
    result = unittest.TextTestRunner(verbosity=2).run(suite)
    if not result.wasSuccessful() or result.testsRun != 1:
        raise SystemExit(1)
    raise SystemExit(SKIPPED if result.skipped else 0)


if __name__ == "__main__":
    main()
