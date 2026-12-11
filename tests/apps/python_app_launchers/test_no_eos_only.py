#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""None of the 18 application launchers accepts EOS alone."""

from __future__ import annotations

import argparse
import importlib.util
from pathlib import Path


def load(repo: Path, app_dir: str, script: str):
    path = repo / "tests/apps" / app_dir / script
    spec = importlib.util.spec_from_file_location(f"{app_dir}_acceptance", path)
    assert spec and spec.loader
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def rejected(check, app: str, output: str) -> None:
    try:
        check(app, output)
    except SystemExit as exc:
        assert exc.code == 1
        return
    raise AssertionError(f"{app} accepted EOS without application-specific output")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path, required=True)
    args = parser.parse_args()
    repo = args.repo.resolve()

    samples = load(repo, "python_samples", "test_python_samples.py")
    output = (
        "PYTHON_SAMPLES_HIP name=AMD Radeon RX 7900 XT arch=gfx1100 "
        "pciDeviceID=0x744c integrated=0\n"
        'creating element "vah264dec"\n'
        'creating element "v4l2src"\n'
        "End-of-stream\nAll sources stopped quitting\n"
    )
    assert len(samples.SCRIPTS) == 14
    assert set(samples.APP_PROBES) == set(samples.SCRIPTS)
    for app in samples.SCRIPTS:
        rejected(samples.check_output, app, output)

    remainder = load(repo, "python_remainder", "test_python_remainder.py")
    output = f'{remainder.HIP_LINE}\ncreating element "vah264dec"\nEnd-of-stream\n'
    assert set(remainder.APP_PROBES) == {"redaction", "segmask", "rtsp-in-rtsp-out"}
    for app in remainder.APP_PROBES:
        rejected(remainder.check, app, output)

    cupy = load(repo, "cupy_multistream", "test_cupy_multistream.py")
    output = f'{cupy.HIP_LINE}\ncreating element "vah264dec"\nEnd-of-stream\nExiting app\n'
    rejected(lambda _app, text: cupy.check(text, {}), "cupy", output)
    print("PYTHON_APP_LAUNCHERS_FUNCTIONAL_OUTPUT EOS-only rejected for 18 applications")


if __name__ == "__main__":
    main()
