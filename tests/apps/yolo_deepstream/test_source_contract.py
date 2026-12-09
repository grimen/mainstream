#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import argparse
import configparser
import subprocess
from pathlib import Path

PIN = "e9b75770ea58713d1cb3902d67c36e11acb888d7"
SOURCE = "examples/nvidia/yolo_deepstream"
URL = "https://github.com/NVIDIA-AI-IOT/yolo_deepstream.git"
REQUIRED = (
    "deepstream_yolo/deepstream_app_config_yolo.txt",
    "deepstream_yolo/config_infer_primary_yoloV4.txt",
    "deepstream_yolo/labels.txt",
    "deepstream_yolo/nvdsinfer_custom_impl_Yolo/nvdsparsebbox_Yolo.cpp",
)


def git(repo, *args):
    result = subprocess.run(
        ["git", "-C", str(repo), *args],
        check=True,
        capture_output=True,
        text=True,
    )
    return result.stdout.strip()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path, required=True)
    args = parser.parse_args()
    repo = args.repo.resolve()

    modules = configparser.ConfigParser()
    modules.read(repo / ".gitmodules")
    section = f'submodule "{SOURCE}"'
    assert section in modules, f"missing submodule section {section}"
    assert modules[section]["path"] == SOURCE
    assert modules[section]["url"] == URL
    entry = git(repo, "ls-files", "--stage", "--", SOURCE)
    assert entry == f"160000 {PIN} 0\t{SOURCE}", f"unexpected source pin: {entry}"

    checkout = repo / SOURCE
    assert git(checkout, "rev-parse", "HEAD") == PIN
    assert not git(checkout, "status", "--porcelain"), "canonical application tree is modified"
    for relative in REQUIRED:
        assert (checkout / relative).is_file(), f"missing canonical file: {relative}"
    print(f"YOLO_DEEPSTREAM_SOURCE pin={PIN} app=deepstream_yolo")


if __name__ == "__main__":
    main()
