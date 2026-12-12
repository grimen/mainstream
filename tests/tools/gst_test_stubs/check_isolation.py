#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Test-only GStreamer stub plugins must not leak into other tests.

Some sample-app tests load stand-in plugins that register real element
names (h264parse, nvdslogger, nvvideoencfilesinkbin, ...). If another test's
registry scan picks one up, that test runs against the stand-in.

Checks:
1. No stub file lies under a GST_PLUGIN_PATH entry that a registered test
   uses, nor under the build's plugin directory (just plugin-path).
2. Without the opt-in (MAINSTREAM_GST_TEST_STUBS=1) or without a private
   GST_REGISTRY a stub registers no element. A scan of the whole build tree, the widest path a developer may put on
   GST_PLUGIN_PATH, with a fresh registry, resolves no element to a stub
   file. Two plugins that register one name win by scan order, so only the
   gate makes this hold for every order.
3. With the opt-in and a private GST_REGISTRY each stub still registers its
   elements, so the stub tests keep working.

usage: check_isolation.py --build-dir B --ctest CTEST STUB_FILE...
"""

from __future__ import annotations

import argparse
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

OPT_IN = "MAINSTREAM_GST_TEST_STUBS"


def test_plugin_paths(ctest: str, build: Path) -> set[Path]:
    listing = subprocess.run(
        [ctest, "--test-dir", str(build), "--show-only=json-v1"],
        capture_output=True,
        text=True,
        check=True,
    )
    paths = {build / "gst-plugins"}
    for test in json.loads(listing.stdout).get("tests", []):
        for prop in test.get("properties", []):
            if prop["name"] not in ("ENVIRONMENT", "ENVIRONMENT_MODIFICATION"):
                continue
            for entry in prop["value"]:
                name, _, value = entry.partition("=")
                if name != "GST_PLUGIN_PATH":
                    continue
                value = re.sub(r"^[a-z_]+:", "", value) if prop["name"] != "ENVIRONMENT" else value
                paths.update(Path(part) for part in value.split(os.pathsep) if part)
    return paths


def inspect(env: dict[str, str], *args: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        ["gst-inspect-1.0", *args],
        env=env,
        capture_output=True,
        text=True,
        timeout=300,
        check=False,
    )


def plugin_listing(result: subprocess.CompletedProcess[str]) -> tuple[str, list[str]]:
    name = re.search(r"(?m)^\s+Name\s+(\S+)", result.stdout)
    # Feature lines of a plugin listing: "  <name>: <long name>".
    features = re.findall(r"(?m)^  ([A-Za-z0-9_-]+): ", result.stdout)
    return (name.group(1) if name else ""), features


def stub_features(
    stub: Path, scratch: Path, opt_in: bool, private: bool = True
) -> tuple[str, list[str]]:
    """Load the stub alone: no other plugin, a fresh registry.

    Without system plugins a conditional stub (h264parse) has no real
    element to defer to, so it shows everything it can register.
    """
    empty = scratch / "empty"
    empty.mkdir(exist_ok=True)
    env = dict(os.environ)
    env.pop(OPT_IN, None)
    registry = scratch / f"{stub.name}-{int(opt_in)}{int(private)}.bin"
    env.update({"GST_PLUGIN_PATH": "", "GST_PLUGIN_SYSTEM_PATH": str(empty)})
    if private:
        env["GST_REGISTRY"] = str(registry)
    else:
        # The default registry, moved under scratch so the user's stays untouched.
        env.pop("GST_REGISTRY", None)
        env["XDG_CACHE_HOME"] = str(scratch / f"cache-{stub.name}")
    if opt_in:
        env[OPT_IN] = "1"
    return plugin_listing(inspect(env, str(stub)))


def element_file(env: dict[str, str], feature: str) -> str | None:
    result = inspect(env, feature)
    if result.returncode != 0:
        return None
    match = re.search(r"(?m)^\s+Filename\s+(\S+)", result.stdout)
    return match.group(1) if match else None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--build-dir", type=Path, required=True)
    parser.add_argument("--ctest", required=True)
    parser.add_argument("stubs", nargs="+", type=Path)
    options = parser.parse_args()
    if shutil.which("gst-inspect-1.0") is None:
        print("SKIP: gst-inspect-1.0 not found")
        return 77
    build = options.build_dir.resolve()
    stubs = [stub.resolve() for stub in options.stubs]
    failures: list[str] = []
    for stub in stubs:
        if not stub.is_file():
            failures.append(f"stub plugin not built: {stub}")
    if failures:
        print("\n".join(f"FAIL: {failure}" for failure in failures))
        return 1

    for path in sorted(test_plugin_paths(options.ctest, build)):
        resolved = path.resolve()
        for stub in stubs:
            if stub.is_relative_to(resolved):
                failures.append(f"stub {stub} is reachable from test plugin path {path}")

    with tempfile.TemporaryDirectory() as tmp:
        scratch = Path(tmp)
        features = {stub: stub_features(stub, scratch, True) for stub in stubs}
        for stub, (plugin, names) in features.items():
            if not plugin or not names:
                failures.append(f"stub {stub} registers no element even with {OPT_IN}=1")
            print(f"stub {stub.name}: {' '.join(names) or '(none)'}")
            _, ungated = stub_features(stub, scratch, False)
            if ungated:
                failures.append(f"stub {stub} registers {' '.join(ungated)} without {OPT_IN}=1")
            _, shared_registry = stub_features(stub, scratch, True, private=False)
            if shared_registry:
                failures.append(
                    f"stub {stub} registers {' '.join(shared_registry)} into the default registry"
                )

        shared = dict(os.environ)
        shared.pop(OPT_IN, None)
        shared["GST_REGISTRY"] = str(scratch / "build-tree.bin")
        shared["GST_PLUGIN_PATH"] = str(build)
        for stub, (plugin, names) in features.items():
            if plugin:
                _, leaked = plugin_listing(inspect(shared, plugin))
                if leaked:
                    failures.append(
                        f"stub plugin {plugin} adds {' '.join(leaked)} to a scan of the build tree"
                    )
            for name in names:
                found = element_file(shared, name)
                if found and Path(found).resolve() == stub:
                    failures.append(
                        f"element {name} resolves to stub {stub} when GST_PLUGIN_PATH is the build tree"
                    )

    if failures:
        print("\n".join(f"FAIL: {failure}" for failure in failures))
        return 1
    print(f"PASS: {len(stubs)} stub plugins stay out of other tests' registries")
    return 0


if __name__ == "__main__":
    sys.exit(main())
