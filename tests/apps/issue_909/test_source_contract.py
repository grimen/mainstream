#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import argparse
import configparser
import json
import subprocess
from pathlib import Path

PIN = "b5363fa47b5539e5c768dcf61065426edd1478a9"
SOURCE = "examples/nvidia/deepstream_tao_apps"
URL = "https://github.com/NVIDIA-AI-IOT/deepstream_tao_apps.git"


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
    catalog = json.loads((repo / "tests/fixtures/issue_909/catalog.json").read_text())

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
    issues = set()
    for name, spec in catalog["variants"].items():
        issues.add(spec["issue"])
        source = checkout / spec["source"]
        assert source.is_file(), f"{name}: missing canonical file {spec['source']}"
    assert issues == set(range(875, 889)), f"incomplete application catalog: {issues}"
    print(
        f"ISSUE_909_SOURCE pin={PIN} applications={len(issues)} variants={len(catalog['variants'])}"
    )


if __name__ == "__main__":
    main()
