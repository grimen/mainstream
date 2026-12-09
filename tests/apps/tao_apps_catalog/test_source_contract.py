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
    catalog = json.loads((repo / "tests/fixtures/tao_apps_catalog/catalog.json").read_text())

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
    for name, spec in catalog["variants"].items():
        source = checkout / spec["source"]
        assert source.is_file(), f"{name}: missing canonical file {spec['source']}"
    # Every upstream app must have a variant: C apps under apps/, Service Maker
    # Python apps under pysm-apps/.
    upstream = {
        p.relative_to(checkout).as_posix()
        for p in (checkout / "apps").glob("tao_*/")
        if p.name != "tao_others" and (p / "Makefile").is_file()
    }
    upstream |= {
        p.relative_to(checkout).as_posix()
        for p in (checkout / "apps/tao_others").iterdir()
        if p.is_dir() and (p / "Makefile").is_file()
    }
    upstream |= {p.parent.relative_to(checkout).as_posix() for p in (checkout / "pysm-apps").rglob("*_app.py")}
    covered = {app for app in upstream for spec in catalog["variants"].values() if spec["source"].startswith(app + "/")}
    assert covered == upstream, f"upstream apps without a variant: {sorted(upstream - covered)}"
    print(
        f"TAO_APPS_CATALOG_SOURCE pin={PIN} applications={len(upstream)} variants={len(catalog['variants'])}"
    )


if __name__ == "__main__":
    main()
