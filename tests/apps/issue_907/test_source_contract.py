#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Issue #907: the 18 applications come from one clean, pinned NVIDIA tree."""

from __future__ import annotations

import argparse
import configparser
import subprocess
from pathlib import Path

PIN = "8ad0349ed7a496fae35ebb21c350641727070b89"
SOURCE = "examples/nvidia/deepstream_python_apps"
URL = "https://github.com/NVIDIA-AI-IOT/deepstream_python_apps.git"
APPS = {
    "deepstream-custom-binding-test": "deepstream_custom_binding_test.py",
    "deepstream-demux-multi-in-multi-out": "deepstream_demux_multi_in_multi_out.py",
    "deepstream-imagedata-multistream-cupy": "deepstream_imagedata-multistream_cupy.py",
    "deepstream-imagedata-multistream-redaction": "deepstream_imagedata-multistream_redaction.py",
    "deepstream-imagedata-multistream": "deepstream_imagedata-multistream.py",
    "deepstream-nvdsanalytics": "deepstream_nvdsanalytics.py",
    "deepstream-opticalflow": "deepstream-opticalflow.py",
    "deepstream-preprocess-test": "deepstream_preprocess_test.py",
    "deepstream-rtsp-in-rtsp-out": "deepstream_test1_rtsp_in_rtsp_out.py",
    "deepstream-segmask": "deepstream_segmask.py",
    "deepstream-segmentation": "deepstream_segmentation.py",
    "deepstream-test1-rtsp-out": "deepstream_test1_rtsp_out.py",
    "deepstream-test1-usbcam": "deepstream_test_1_usb.py",
    "deepstream-test1": "deepstream_test_1.py",
    "deepstream-test2": "deepstream_test_2.py",
    "deepstream-test3": "deepstream_test_3.py",
    "deepstream-test4": "deepstream_test_4.py",
    "runtime_source_add_delete": "deepstream_rt_src_add_del.py",
}


def git(repo: Path, *args: str) -> str:
    result = subprocess.run(
        ["git", "-C", str(repo), *args],
        check=True,
        capture_output=True,
        text=True,
    )
    return result.stdout.strip()


def main() -> None:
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
    for app, script in APPS.items():
        assert (checkout / "apps" / app / script).is_file(), f"missing {app}/{script}"
    print(f"ISSUE_907_SOURCE pin={PIN} apps={len(APPS)}")


if __name__ == "__main__":
    main()
