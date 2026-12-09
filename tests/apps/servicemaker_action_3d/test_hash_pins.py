#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Acceptance must reject absent and changed real model/runtime pins."""

from __future__ import annotations

import hashlib
import os
import tempfile
from pathlib import Path

from run_acceptance import required_path, verify_open_sequence_provenance, verify_pins


def rejected(manifest: dict, files: dict[str, Path]) -> bool:
    try:
        verify_pins(manifest, files)
    except RuntimeError:
        return True
    return False


def main() -> None:
    with tempfile.TemporaryDirectory(prefix="servicemaker_action_3d-pins-") as temp:
        path = Path(temp) / "input"
        path.write_bytes(b"known test bytes")
        files = {
            key: path
            for key in (
                "real_cpp_app",
                "model_onnx",
                "open_sequence_preprocess_lib",
                "model_labels",
            )
        }
        digest = hashlib.sha256(path.read_bytes()).hexdigest()
        pins = {key: digest for key in files}
        manifest = {"acceptance_sha256": pins}
        verify_pins(manifest, files)
        pins["model_onnx"] = None
        assert rejected(manifest, files)
        pins["model_onnx"] = "0" * 64
        assert rejected(manifest, files)
        pins["model_onnx"] = digest
        files["model_onnx"] = Path(temp) / "absent"
        assert rejected(manifest, files)
        blocked = {
            "open_sequence_provenance": {
                "source_path": None,
                "source_sha256": None,
                "review_url": None,
            }
        }
        try:
            verify_open_sequence_provenance(blocked, Path(temp), path)
        except RuntimeError:
            pass
        else:
            raise AssertionError("unreviewed open sequence library accepted")
        old = os.environ.get("SERVICEMAKER_ACTION_3D_OPEN_SEQUENCE_LIB")
        os.environ["SERVICEMAKER_ACTION_3D_OPEN_SEQUENCE_LIB"] = (
            "/opt/nvidia/deepstream/deepstream/lib/libnvds_custom_sequence_preprocess.so"
        )
        try:
            try:
                required_path("SERVICEMAKER_ACTION_3D_OPEN_SEQUENCE_LIB", "file")
            except RuntimeError:
                pass
            else:
                raise AssertionError("closed NVIDIA library path accepted")
        finally:
            if old is None:
                os.environ.pop("SERVICEMAKER_ACTION_3D_OPEN_SEQUENCE_LIB", None)
            else:
                os.environ["SERVICEMAKER_ACTION_3D_OPEN_SEQUENCE_LIB"] = old
    print("Service Maker 3D action acceptance pin and closed-path preflight passed")


if __name__ == "__main__":
    main()
