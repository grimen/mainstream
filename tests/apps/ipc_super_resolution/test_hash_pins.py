#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Acceptance must fail closed on absent or changed real-runtime inputs."""

from __future__ import annotations

import hashlib
import tempfile
from pathlib import Path

from run_acceptance import verify_pins


def reject(manifest: dict, files: dict[str, Path]) -> bool:
    try:
        verify_pins(manifest, files)
    except RuntimeError:
        return True
    return False


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="ipc_super_resolution-pins-") as temp:
        path = Path(temp) / "input"
        path.write_bytes(b"test input")
        files = {
            name: path
            for name in (
                "real_app",
                "sr_custom_lib",
                "super_resolution.onnx",
                "super_resolution.onnx.data",
                "unixfd_plugin",
                "pgie_config",
                "sgie_config",
                "sr_config",
            )
        }
        value = hashlib.sha256(path.read_bytes()).hexdigest()
        pins = {name: value for name in files}
        manifest = {"acceptance_sha256": pins}
        assert verify_pins(manifest, files) == pins
        pins["super_resolution.onnx"] = None
        assert reject(manifest, files)
        pins["super_resolution.onnx"] = "0" * 64
        assert reject(manifest, files)
    print("IPC super-resolution hash-pin preflight passed")


if __name__ == "__main__":
    main()
