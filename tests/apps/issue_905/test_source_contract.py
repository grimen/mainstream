#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors

import argparse
import hashlib
import json
import subprocess
from pathlib import Path

PATCHED = {
    "src/apps/sample_apps/deepstream-appsrc-test/deepstream_appsrc_test_app.c": "patches/0002-appsrc-appsink-eos.patch",
    "src/apps/sample_apps/deepstream-dynamicsrcbin-test/README": "patches/0003-dynamicsrcbin-sample.md",
    "src/apps/sample_apps/deepstream-dynamicsrcbin-test/deepstream_dynamicsrcbin_test.c": "patches/0003-dynamicsrcbin-sample.md",
    "src/apps/sample_apps/deepstream-testsr/deepstream_test_sr_app.c": "patches/0004-testsr-graceful-eos.patch",
}
PATCHED_SHA256 = {
    "src/apps/sample_apps/deepstream-appsrc-test/deepstream_appsrc_test_app.c": "4edf7ca1684a7fe1bd3d2f075994bb10ba62eeced5734732eeaf403eb982b634",
    "src/apps/sample_apps/deepstream-dynamicsrcbin-test/README": "7f62de54ff0818c9b67f2cdf987b30c66f723d359cd13f866f37b24f13f2e7c2",
    "src/apps/sample_apps/deepstream-dynamicsrcbin-test/deepstream_dynamicsrcbin_test.c": "d67bfee3f195c5bc0ccb32b2a0c0ee967fa2d69a9aa192b0142770ec7ef9bc64",
    "src/apps/sample_apps/deepstream-testsr/deepstream_test_sr_app.c": "697c85efee0e19d9558e9c42cf953bd50aad51c47d9d21248e38656dc135ebc4",
}


def git(repo, *args):
    result = subprocess.run(
        ["git", "-C", str(repo), *args], check=True, capture_output=True, text=True
    )
    return result.stdout


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path, required=True)
    args = parser.parse_args()
    repo = args.repo.resolve()
    catalog = json.loads((repo / "tests/fixtures/issue_905/catalog.json").read_text())
    apps = catalog["applications"]
    issues = {app["issue"] for app in apps}
    expected = {804, 805, 806, *range(808, 823), *range(824, 839)}
    assert len(apps) == 33 and issues == expected, "SDK catalog must contain all 33 child issues"
    assert len({app["name"] for app in apps}) == len(apps), "duplicate application"

    pin = catalog["source_revision"]
    git(repo, "cat-file", "-e", f"{pin}^{{commit}}")
    for app in apps:
        tree = repo / catalog["source_root"] / app["name"]
        assert tree.is_dir(), f"#{app['issue']}: missing {tree}"
        sources = [p for p in tree.rglob("*") if p.suffix in (".c", ".cc", ".cpp")]
        assert sources, f"#{app['issue']}: no application sources in {tree}"
        assert (tree / "Makefile").is_file(), f"#{app['issue']}: missing upstream Makefile"
        if app.get("unsupported_reason"):
            assert not app["tests"], f"#{app['issue']}: unsupported path must not report PASS"
            continue
        assert app["evidence"], f"#{app['issue']}: no app-specific output oracle"
        if app["issue"] not in (809, 832, 834):
            assert app["tests"], f"#{app['issue']}: no acceptance test"

    changed = set(git(repo, "diff", "--name-only", pin, "--", catalog["source_root"]).splitlines())
    assert changed == set(PATCHED), (
        f"unrecorded SDK source changes: {sorted(changed ^ set(PATCHED))}"
    )
    for source, patch in PATCHED.items():
        content = (repo / source).read_bytes()
        assert hashlib.sha256(content).hexdigest() == PATCHED_SHA256[source], (
            f"patched content differs from the reviewed snapshot: {source}"
        )
        assert (repo / patch).is_file(), f"missing patch record {patch}"
        if source.endswith((".c", ".cpp")):
            assert "mainstream patch" in content.decode().lower()
    uncommitted = git(repo, "diff", "--name-only", "--", catalog["source_root"]).splitlines()
    assert not uncommitted, f"uncommitted application source changes: {uncommitted}"
    print(f"ISSUE_905_SOURCE pin={pin} applications={len(apps)} recorded_patches={len(PATCHED)}")


if __name__ == "__main__":
    main()
