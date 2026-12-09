#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""Preserve final raw observations, source closure, tools and executable artifacts."""

import argparse
import json
import shutil
import subprocess
import sys
from pathlib import Path

from audit_checks import closure_differences, commit_closure, resolve_commit
from final_protocol import SOURCE_TREES, source_closure
from run_comparison import LEGACY

sys.path.insert(0, str(LEGACY))
from environment import sha256  # noqa: E402


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument(
        "--checkout",
        type=Path,
        required=True,
        help="git checkout that holds the commit the measured source tree was copied from",
    )
    parser.add_argument("--runtime-commit", default="HEAD", help="revision in that checkout")
    args = parser.parse_args()
    root, output = args.root.resolve(), args.output.resolve()
    if output.exists() or output.is_relative_to(root):
        parser.error("choose a fresh output outside the native experiment root")
    # The recorded commit is resolved and compared with the measured sources, never asserted.
    commit = resolve_commit(args.checkout, args.runtime_commit)
    if commit is None:
        parser.error(f"{args.runtime_commit} is not a commit in {args.checkout}")
    changed = closure_differences(
        source_closure(root / "source"),
        commit_closure(args.checkout, commit, SOURCE_TREES, source_closure),
    )
    if changed:
        parser.error(f"measured sources differ from {commit}: {changed[:10]}")
    output.mkdir(parents=True)
    staging = output / "evidence"
    staging.mkdir()
    omitted = {}
    for path in sorted(root.rglob("*")):
        if not path.is_file() or path.is_symlink():
            continue
        relative = path.relative_to(root)
        parts = relative.parts
        if "__pycache__" in parts or path.suffix == ".pyc" or path.name == "gst-registry.bin":
            continue
        if parts[0] == "source":
            text = str(relative)
            keep = (
                text.startswith(
                    (
                        "source/src/",
                        "source/includes/",
                        "source/tools/yolo_deepstream/deepstream_yolo/nvdsinfer_custom_impl_Yolo/",
                    )
                )
                and (
                    path.suffix in (".c", ".cpp", ".cu", ".h", ".hpp", ".cmake")
                    or path.name == "CMakeLists.txt"
                )
                or text.startswith(
                    ("source/tests/perf/provider_pipeline_parity/", "source/tests/perf/ds_parity/")
                )
                and "results" not in parts
                and path.suffix in (".py", ".c", ".h", ".cpp", ".sh")
                or text.startswith(
                    (
                        "source/tests/libs/gstelements/nvinfer/",
                        "source/tests/libs/gstelements/videoconvert/",
                    )
                )
                or text.startswith("source/build/release/gst-plugins/")
                or path.name == "CMakeCache.txt"
                or text.endswith(
                    (
                        "/apps/mainstream-app/deepstream-app",
                        "/libnvinfer_yolo_reference.so",
                        "/link.txt",
                    )
                )
            )
            if not keep:
                continue
        if (
            path.suffix in (".mxr", ".engine", ".onnx", ".mp4")
            or "mxr-cache" in parts
            or "assets" in parts
            and path.suffix not in (".so", ".txt", ".ini", ".json")
        ):
            omitted[str(relative)] = sha256(path)
            continue
        target = staging / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)
    (staging / "OMITTED-INPUTS.json").write_text(json.dumps(omitted, indent=2) + "\n")
    files = {
        str(p.relative_to(staging)): sha256(p) for p in sorted(staging.rglob("*")) if p.is_file()
    }
    (output / "FILES.json").write_text(json.dumps(files, indent=2) + "\n")
    archive = output / "final-evidence.tar.zst"
    subprocess.run(["tar", "--zstd", "-cf", str(archive), "-C", str(staging), "."], check=True)
    record = dict(
        archive=archive.name,
        sha256=sha256(archive),
        bytes=archive.stat().st_size,
        files=len(files),
        omitted_inputs=len(omitted),
        runtime_commit=commit,
    )
    (output / "ARCHIVE.json").write_text(json.dumps(record, indent=2) + "\n")
    shutil.rmtree(staging)
    print(json.dumps(record), flush=True)


if __name__ == "__main__":
    main()
