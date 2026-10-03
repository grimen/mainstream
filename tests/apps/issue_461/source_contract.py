#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 mainstream contributors
"""Check the unchanged sample's public custom-layout contract."""

import argparse
import hashlib
import json
import pathlib
import re
import sys


def digest(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def require(pattern: str, text: str, description: str) -> None:
    if not re.search(pattern, text, flags=re.MULTILINE | re.DOTALL):
        raise AssertionError(f"sample no longer proves {description}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repository", type=pathlib.Path, required=True)
    args = parser.parse_args()
    root = args.repository.resolve()
    fixture_root = root / "tests/fixtures/issue_461"
    manifest = json.loads((fixture_root / "manifest.json").read_text())
    sample_root = root / manifest["sample"]["path"]
    source = sample_root / "custom_tiler_cfg.c"
    layout = sample_root / "custom_tiler_layout.c"
    header = sample_root / "nvdstilerconfig.h"

    if digest(source) != manifest["sample"]["source_sha256"]:
        raise AssertionError("unmodified sample source hash changed; refresh contract deliberately")
    if digest(layout) != manifest["sample"]["layout_sha256"]:
        raise AssertionError("unmodified layout source hash changed; refresh contract deliberately")
    if digest(header) != manifest["sample"]["header_sha256"]:
        raise AssertionError(
            "unmodified custom-tile header hash changed; refresh contract deliberately"
        )

    text = source.read_text()
    layout_text = layout.read_text()
    require(
        r"tiles\[0\].*?x\s*=\s*0\.00f.*?y\s*=\s*0\.00f.*?width\s*=\s*\(n\s*>=\s*3\s*\?\s*0\.66f.*?height\s*=\s*1\.00f",
        layout_text,
        "source 0 custom rectangle",
    )
    require(
        r"tiles\[1\].*?x\s*=\s*\(n\s*>=\s*3\s*\?\s*0\.66f.*?y\s*=\s*0\.00f.*?width\s*=\s*\(n\s*>=\s*3\s*\?\s*0\.34f.*?height\s*=\s*\(n\s*>=\s*3\s*\?\s*0\.50f",
        layout_text,
        "source 1 custom rectangle",
    )
    require(
        r"tiles\[2\].*?x\s*=\s*0\.66f.*?y\s*=\s*0\.50f.*?width\s*=\s*0\.34f.*?height\s*=\s*0\.50f",
        layout_text,
        "source 2 custom rectangle",
    )
    require(
        r'g_object_set\s*\(\s*G_OBJECT\(app\.tiler\).*?"custom-tile-config"\s*,\s*\(gpointer\)app\.cfg',
        text,
        "custom-tile-config property assignment",
    )
    require(
        r'g_object_set\s*\(\s*G_OBJECT\(app\.tiler\).*?"rows"\s*,\s*rows.*?"columns"\s*,\s*cols.*?"width"\s*,\s*1280.*?"height"\s*,\s*720',
        text,
        "1280x720 output dimensions",
    )
    print("PASS: unchanged sample contract and hashes match the recorded model")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, KeyError, OSError, json.JSONDecodeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
