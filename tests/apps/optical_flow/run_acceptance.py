#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Opt-in AMD acceptance for the unchanged upstream optical-flow app."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from test_contract import assert_run


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--cpu-binary", type=Path, required=True)
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--plugin-dir", type=Path, required=True)
    parser.add_argument("--repo", type=Path, required=True)
    args = parser.parse_args()
    if os.environ.get("OPTICAL_FLOW_AMD_ACCEPTANCE") != "1":
        print("SKIP: set OPTICAL_FLOW_AMD_ACCEPTANCE=1 for serial AMD app acceptance")
        return 0

    real_app = Path(os.environ.get("OPTICAL_FLOW_REAL_APP", ""))
    if not real_app.is_file():
        raise RuntimeError("OPTICAL_FLOW_REAL_APP must point to a separately built real-runtime app")
    if real_app.resolve() == args.cpu_binary.resolve():
        raise RuntimeError("CPU stand-in binary cannot be used for AMD acceptance")
    if b"mainstream-test3-standin-stream-eos" in real_app.read_bytes():
        raise RuntimeError("real app contains the test stream-EOS stand-in")
    assert args.cpu_binary.is_file() and args.probe.is_file(), "build CPU check and probe first"
    nvof_plugin = args.plugin_dir / "gstnvof.so"
    assert nvof_plugin.is_file(), nvof_plugin

    fixture_dir = args.repo / "tests/fixtures/optical_flow"
    manifest_path = fixture_dir / "manifest.json"
    item = json.loads(manifest_path.read_text())["fixture"]
    media = fixture_dir / item["path"]
    assert hashlib.sha256(media.read_bytes()).hexdigest() == item["sha256"]
    with tempfile.TemporaryDirectory(prefix="optical_flow-") as temp:
        work = Path(temp)
        env = os.environ.copy()
        env["GST_PLUGIN_PATH"] = str(args.plugin_dir)
        env["GST_REGISTRY"] = str(work / "registry.bin")
        env["LD_PRELOAD"] = str(args.probe.resolve())
        env["OPTICAL_FLOW_NVOF_PLUGIN"] = str(nvof_plugin.resolve())
        env["GST_DEBUG_NO_COLOR"] = "1"
        command = ["timeout", "-k", "5", "600", str(real_app.resolve()), media.resolve().as_uri()]
        result = subprocess.run(command, cwd=work, env=env, text=True, capture_output=True)
        output = result.stdout + result.stderr
        (work / "app.log").write_text(output)
        print(f"command={' '.join(command)} exit={result.returncode}")
        print(output)
        assert result.returncode == 0, (result.returncode, output[-4000:])
        assert_run(output)
        print(f"Optical flow AMD acceptance passed fixture_sha256={item['sha256']}")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, RuntimeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
