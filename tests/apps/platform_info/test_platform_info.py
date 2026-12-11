#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Stock platform_info.py learns integrated versus discrete.

HIP_VISIBLE_DEVICES=0 is the RX 7900 XT (discrete).
HIP_VISIBLE_DEVICES=1 is the Radeon 780M (integrated).
This is not a CUDA runtime.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import textwrap
from pathlib import Path

MARKER = "PLATFORM_INFO_PLATFORM_INFO"
PIN = "8ad0349ed7a496fae35ebb21c350641727070b89"


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    raise SystemExit(1)


def find_apps(repo: Path, build: Path) -> Path:
    env = os.environ.get("DEEPSTREAM_PYTHON_APPS")
    if env and (Path(env) / "apps/common/platform_info.py").is_file():
        return Path(env)
    linked = repo / "examples/nvidia/deepstream_python_apps"
    if (linked / "apps/common/platform_info.py").is_file():
        return linked
    dest = build / "deepstream_python_apps"
    if not dest.exists():
        subprocess.run(
            [
                "git",
                "clone",
                "--filter=blob:none",
                "https://github.com/NVIDIA-AI-IOT/deepstream_python_apps.git",
                str(dest),
            ],
            check=True,
        )
        subprocess.run(["git", "-C", str(dest), "checkout", PIN], check=True)
    script = dest / "apps/common/platform_info.py"
    if not script.is_file():
        fail(f"platform_info.py missing under {dest}")
    return dest


def ask(repo: Path, apps: Path, visible: str) -> str:
    child = textwrap.dedent(
        f"""
        import importlib.util
        import os
        import sys
        os.environ["HIP_VISIBLE_DEVICES"] = {visible!r}
        sys.path.insert(0, {str(repo / "src/bindings")!r})
        spec = importlib.util.spec_from_file_location(
            "platform_info", {str(apps / "apps/common/platform_info.py")!r})
        mod = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(mod)
        print("integrated=" + str(int(mod.PlatformInfo().is_integrated_gpu())))
        """
    )
    env = os.environ.copy()
    env["HIP_VISIBLE_DEVICES"] = visible
    env["PYTHONPATH"] = str(repo / "src/bindings")
    # Importing apps/common/platform_info.py must not leave __pycache__ in the
    # pinned checkout; python_app_launchers_python_apps_source requires it clean.
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env.pop("MAINSTREAM_PYDS_BOOTSTRAP_HOOK", None)
    result = subprocess.run(
        [sys.executable, "-c", child],
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=60,
        check=False,
    )
    if result.returncode != 0:
        fail(f"HIP_VISIBLE_DEVICES={visible} exit {result.returncode}:\n{result.stdout}")
    return result.stdout


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    args = parser.parse_args()
    repo = args.repo.resolve()
    build = args.build.resolve()
    apps = find_apps(repo, build)
    discrete = ask(repo, apps, "0")
    integrated = ask(repo, apps, "1")
    if "integrated=0" not in discrete:
        fail(f"7900 was not discrete:\n{discrete}")
    if "AMD Radeon RX 7900 XT" not in discrete or "pciDeviceID=0x744c" not in discrete:
        fail(f"discrete query was not the 7900 XT:\n{discrete}")
    if "gfx1100" not in discrete:
        fail(f"discrete query was not gfx1100:\n{discrete}")
    if "integrated=1" not in integrated:
        fail(f"780M was not integrated:\n{integrated}")
    if "gfx1103" not in integrated:
        fail(f"integrated query was not gfx1103:\n{integrated}")
    print(MARKER)
    print("platform_info reports discrete on the 7900 XT and integrated on the 780M")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
