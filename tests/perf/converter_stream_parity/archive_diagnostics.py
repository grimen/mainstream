#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Preserve converter diagnostics, their runtime checkpoints, and raw file digests."""

import argparse
import hashlib
import json
import shutil
import subprocess
from pathlib import Path


def digest(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    root, output = args.root.resolve(), args.output.resolve()
    if output.exists() or output.is_relative_to(root):
        parser.error("choose a fresh output outside the native experiment root")
    output.mkdir(parents=True)
    staging = output / "evidence"
    staging.mkdir()
    omitted = {}
    for path in sorted(root.rglob("*")):
        if not path.is_file() or path.is_symlink():
            continue
        relative = path.relative_to(root)
        parts = relative.parts
        if parts[0] == "source":
            keep = (
                str(relative).startswith("source/src/libs/gstelements/videoconvert/")
                or str(relative).startswith("source/tests/libs/gstelements/videoconvert/")
                or str(relative).startswith("source/tests/perf/converter_stream_parity/")
                or str(relative).startswith("source/build/release/gst-plugins/")
                or str(relative) == "source/build/release/CMakeCache.txt"
                or str(relative).endswith("/apps/mainstream-app/deepstream-app")
            )
            if not keep:
                continue
        if (
            "mxr-cache" in parts
            or path.suffix in (".mxr", ".engine")
            or "__pycache__" in parts
            or path.suffix == ".pyc"
            or path.name == "gst-registry.bin"
            or "assets" in parts
            and path.suffix != ".so"
        ):
            if "assets" in parts or "mxr-cache" in parts or path.suffix in (".mxr", ".engine"):
                omitted[str(relative)] = digest(path)
            continue
        target = staging / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
    (staging / "OMITTED-INPUTS.json").write_text(json.dumps(omitted, indent=2) + "\n")
    files = {
        str(p.relative_to(staging)): digest(p) for p in sorted(staging.rglob("*")) if p.is_file()
    }
    (output / "FILES.json").write_text(json.dumps(files, indent=2) + "\n")
    archive = output / "converter-evidence.tar.zst"
    subprocess.run(["tar", "--zstd", "-cf", str(archive), "-C", str(staging), "."], check=True)
    record = dict(
        archive=archive.name,
        sha256=digest(archive),
        bytes=archive.stat().st_size,
        files=len(files),
        omitted_inputs=len(omitted),
        runtime_commit="45ff0961",
        historical_checkpoints={
            "stream-only-checkpoint": "163ac07a",
            "ready-shared-checkpoint": "e07072b4",
        },
    )
    (output / "ARCHIVE.json").write_text(json.dumps(record, indent=2) + "\n")
    shutil.rmtree(staging)
    print(json.dumps(record), flush=True)


if __name__ == "__main__":
    main()
