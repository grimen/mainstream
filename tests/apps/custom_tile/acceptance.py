#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 mainstream contributors
"""Fail-closed verifier for externally captured AMD acceptance evidence."""

import argparse
import os
import pathlib
import sys

from oracle import verify


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", type=pathlib.Path, required=True)
    parser.add_argument("--evidence", type=pathlib.Path)
    parser.add_argument("--frame", type=pathlib.Path)
    args = parser.parse_args()

    if os.environ.get("CUSTOM_TILE_ENABLE_HARDWARE") != "1":
        print("SKIP: custom tile AMD acceptance requires explicit CUSTOM_TILE_ENABLE_HARDWARE=1")
        return 77
    if args.evidence is None or args.frame is None:
        print("FAIL: hardware opt-in requires --evidence and --frame", file=sys.stderr)
        return 2
    try:
        verify(
            args.repository.resolve(), args.evidence.resolve(), args.frame.resolve(), hardware=True
        )
    except (AssertionError, KeyError, OSError, ValueError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        return 1
    print("PASS: hardware evidence satisfies the custom tile decoded-output contract")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
