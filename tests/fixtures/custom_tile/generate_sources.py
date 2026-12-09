#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) 2026 mainstream contributors
"""Generate deterministic solid-colour source frames and check their hashes."""

import argparse
import hashlib
import json
import pathlib
import sys


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--manifest", type=pathlib.Path, required=True)
    parser.add_argument("--output-dir", type=pathlib.Path, required=True)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_text())
    width = manifest["source_frame"]["width"]
    height = manifest["source_frame"]["height"]
    frames = manifest["source_frame"]["frames_per_source"]
    args.output_dir.mkdir(parents=True, exist_ok=True)

    for source in manifest["sources"]:
        payload = f"P6\n{width} {height}\n255\n".encode() + bytes(source["rgb"]) * (width * height)
        actual = hashlib.sha256(payload).hexdigest()
        if actual != source["ppm_sha256"]:
            raise AssertionError(f"source {source['source_id']} fixture hash mismatch")
        source_dir = args.output_dir / f"source-{source['source_id']}"
        source_dir.mkdir(exist_ok=True)
        for frame in range(frames):
            (source_dir / f"frame-{frame:03}.ppm").write_bytes(payload)
    print(f"PASS: generated {len(manifest['sources']) * frames} deterministic source frames")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, KeyError, OSError, ValueError, json.JSONDecodeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
