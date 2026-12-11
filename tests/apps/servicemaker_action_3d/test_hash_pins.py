#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Acceptance must reject absent and changed real model/runtime pins."""

from __future__ import annotations

import hashlib
import os
import tempfile
from pathlib import Path

from run_acceptance import (
    amd_gpu_present,
    required_path,
    verify_open_sequence_provenance,
    verify_pins,
)


def rejected(manifest: dict, files: dict[str, Path], instrumented_app: bool = False) -> bool:
    try:
        verify_pins(manifest, files, instrumented_app=instrumented_app)
    except RuntimeError:
        return True
    return False


def coverage_build_switch(temp: Path) -> None:
    """A coverage build cannot reproduce the pinned app binary. Its switch
    waives only that one pin, and only for an app that is instrumented."""
    plain = temp / "plain-app"
    plain.write_bytes(b"\x7fELF uninstrumented app")
    instrumented = temp / "instrumented-app"
    instrumented.write_bytes(b"\x7fELF __gcov_init app.cpp.gcda")
    data = temp / "data"
    data.write_bytes(b"pinned data")
    good = hashlib.sha256(data.read_bytes()).hexdigest()
    other = "1" * 64
    pins = {
        "real_cpp_app": other,
        "model_onnx": good,
        "open_sequence_preprocess_lib": good,
        "model_labels": good,
    }
    manifest = {"acceptance_sha256": pins}
    files = {
        "real_cpp_app": instrumented,
        "model_onnx": data,
        "open_sequence_preprocess_lib": data,
        "model_labels": data,
    }
    # A real run compares every pin, instrumented binary or not.
    assert rejected(manifest, files)
    # The coverage switch accepts the instrumented app whatever its hash...
    verify_pins(manifest, files, instrumented_app=True)
    # ...but not an uninstrumented one: the switch cannot launder a real run.
    files["real_cpp_app"] = plain
    assert rejected(manifest, files, instrumented_app=True)
    files["real_cpp_app"] = instrumented
    # The app pin itself must still be an approved SHA-256.
    pins["real_cpp_app"] = None
    assert rejected(manifest, files, instrumented_app=True)
    pins["real_cpp_app"] = other
    # Every other pin is still compared under the switch.
    pins["model_onnx"] = other
    assert rejected(manifest, files, instrumented_app=True)
    pins["model_onnx"] = good
    files["real_cpp_app"] = temp / "absent"
    assert rejected(manifest, files, instrumented_app=True)


def gpu_gate(temp: Path) -> None:
    """No /dev/kfd skips (77), unless MAINSTREAM_REQUIRE_AMD=1 makes it fail."""
    present = temp / "kfd"
    present.write_bytes(b"")
    absent = temp / "no-kfd"
    assert amd_gpu_present(present, {})
    assert amd_gpu_present(present, {"MAINSTREAM_REQUIRE_AMD": "1"})
    assert not amd_gpu_present(absent, {})
    try:
        amd_gpu_present(absent, {"MAINSTREAM_REQUIRE_AMD": "1"})
    except RuntimeError:
        pass
    else:
        raise AssertionError("MAINSTREAM_REQUIRE_AMD=1 accepted a host without /dev/kfd")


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
        coverage_build_switch(Path(temp))
        gpu_gate(Path(temp))
    print("Service Maker 3D action acceptance pin and closed-path preflight passed")


if __name__ == "__main__":
    main()
