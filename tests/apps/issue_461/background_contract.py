#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Prove why the unchanged app cannot exercise the background requirement."""

import argparse
import hashlib
import json
import pathlib
import re
import sys


def digest(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", type=pathlib.Path, required=True)
    args = parser.parse_args()
    root = args.repository.resolve()
    fixture_root = root / "tests/fixtures/issue_461"
    manifest = json.loads((fixture_root / "manifest.json").read_text())
    model = json.loads((fixture_root / "layout-model.json").read_text())
    blocker = json.loads((fixture_root / "background-blocker.json").read_text())
    sample = root / manifest["sample"]["path"]
    source = sample / "custom_tiler_cfg.c"
    layout = sample / "custom_tiler_layout.c"
    source_text = source.read_text()
    layout_text = layout.read_text()

    source_hash = digest(source)
    if source_hash != manifest["sample"]["source_sha256"]:
        raise AssertionError("sample source hash differs from the fixture manifest")
    if source_hash != blocker["evidence"]["sample_source_sha256"]:
        raise AssertionError("background blocker was not recorded for this sample source")
    if model["background"]["area_pixels"] != 0 or model["background"]["probes"]:
        raise AssertionError("blocker is stale: the model now contains background evidence")

    # For N >= 3 the first three hardcoded rectangles partition the canvas.
    # N=1 makes tile 0 full-screen; N=2 makes both tiles full-screen.
    required_patterns = (
        r"tiles\[0\].*?width\s*=\s*\(n\s*>=\s*3\s*\?\s*0\.66f\s*:\s*1\.0f\).*?height\s*=\s*1\.00f",
        r"tiles\[1\].*?x\s*=\s*\(n\s*>=\s*3\s*\?\s*0\.66f\s*:\s*0\.00f\).*?width\s*=\s*\(n\s*>=\s*3\s*\?\s*0\.34f\s*:\s*1\.0f\s*-\s*tiles\[0\]\.x\)",
        r"tiles\[2\].*?x\s*=\s*0\.66f.*?y\s*=\s*0\.50f.*?width\s*=\s*0\.34f.*?height\s*=\s*0\.50f",
    )
    if not all(
        re.search(pattern, layout_text, re.MULTILINE | re.DOTALL) for pattern in required_patterns
    ):
        raise AssertionError("hardcoded full-canvas coverage proof no longer matches the sample")
    if "--tiles" not in source_text:
        raise AssertionError("default-layout proof lost the --tiles gap opt-in")

    width, height = model["canvas"]
    uncovered = 0
    for y in range(height):
        py = (y + 0.5) / height
        for x in range(width):
            px = (x + 0.5) / width
            if not any(
                tile["x"] <= px < tile["x"] + tile["width"]
                and tile["y"] <= py < tile["y"] + tile["height"]
                for tile in model["tiles"]
            ):
                uncovered += 1
    if uncovered != 0:
        raise AssertionError(f"model unexpectedly leaves {uncovered} background pixels")

    print("PASS: default no-option layout covers the canvas; a no-tiles frame has no background pixel")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, KeyError, OSError, ValueError, json.JSONDecodeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
