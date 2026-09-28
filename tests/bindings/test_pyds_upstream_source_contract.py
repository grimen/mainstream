# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Issue #446 source and binding inventory from the two pinned upstream SHAs."""

import ast
import os
import pathlib
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).parent))
sys.path.insert(0, str(pathlib.Path(__file__).parents[2] / "src/bindings"))

import pyds  # noqa: E402
from run_pyds_extended_samples import APP_SCRIPTS  # noqa: E402

BASE_SHA = "8ad0349ed7a496fae35ebb21c350641727070b89"
SSD_SHA = "6fdeefb7128435873f7794d2242ed48a1471ad7e"
SCRIPTS = {f"deepstream-test{i}": f"deepstream_test_{i}.py" for i in range(1, 5)}
SCRIPTS.update(APP_SCRIPTS)


def git(repo, *args):
    return subprocess.run(
        ["git", "-C", str(repo), *args], capture_output=True, text=True, check=True
    ).stdout.strip()


def main():
    base = os.environ.get("DEEPSTREAM_PYTHON_APPS")
    if not base:
        print("SKIP: pinned upstream Python apps unavailable")
        return
    base = pathlib.Path(base).resolve()
    assert git(base, "rev-parse", "HEAD") == BASE_SHA
    assert not git(base, "status", "--porcelain"), "pinned upstream tree was modified"
    ssd = os.environ.get("DEEPSTREAM_PYTHON_APPS_SSD")
    if ssd:
        ssd = pathlib.Path(ssd).resolve()
        assert git(ssd, "rev-parse", "HEAD") == SSD_SHA
        assert not git(ssd, "status", "--porcelain"), "pinned SSD tree was modified"
    assert len(SCRIPTS) == 15
    for app, script in SCRIPTS.items():
        rel = f"apps/{app}/{script}"
        if app == "deepstream-ssd-parser" and not ssd:
            source = git(base, "show", f"{SSD_SHA}:{rel}")
        else:
            root = ssd if app == "deepstream-ssd-parser" else base
            source = (root / rel).read_text()
        tree = ast.parse(source, filename=rel)
        used = {
            node.attr
            for node in ast.walk(tree)
            if isinstance(node, ast.Attribute)
            and isinstance(node.value, ast.Name)
            and node.value.id == "pyds"
        }
        missing = sorted(name for name in used if not hasattr(pyds, name))
        assert not missing, f"{app}: unavailable pyds names {missing}"
    print("15 pinned upstream apps unchanged; every direct pyds name resolves")


if __name__ == "__main__":
    main()
