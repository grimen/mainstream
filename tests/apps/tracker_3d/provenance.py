#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Path-bound identity and freshness checks for a future trusted observer."""

import hashlib
import os
import pathlib
import uuid


CLOSED_PREFIX = "/opt/nvidia/deepstream/deepstream"


def map_closed(path: pathlib.Path) -> pathlib.Path:
    """Rewrite the pinned /opt/nvidia prefix the same way mainstream-app does.

    MAINSTREAM_SAMPLE_ROOT is the unmodified-config mapping. Without it, the
    absolute path is unchanged and a missing NVIDIA tree stays a hard failure.
    """
    root = os.environ.get("MAINSTREAM_SAMPLE_ROOT", "")
    text = str(path)
    if not root or not text.startswith(CLOSED_PREFIX):
        return path
    rest = text[len(CLOSED_PREFIX) :]
    if rest and not rest.startswith("/"):
        return path
    if rest.startswith("/"):
        rest = rest[1:]
    base = pathlib.Path(root)
    return base / rest if rest else base


def digest(path: pathlib.Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def snapshot(path: pathlib.Path) -> dict[str, object]:
    resolved = path.resolve(strict=True)
    stat = resolved.stat()
    if not resolved.is_file():
        raise AssertionError(f"identity path is not a regular file: {resolved}")
    return {
        "path": str(resolved),
        "sha256": digest(resolved),
        "size": stat.st_size,
        "mtime_ns": stat.st_mtime_ns,
    }


def verify_snapshot(label: str, recorded: object, actual_path: pathlib.Path) -> None:
    if not isinstance(recorded, dict):
        raise AssertionError(f"missing identity snapshot: {label}")
    actual = snapshot(actual_path)
    if recorded != actual:
        raise AssertionError(f"identity mismatch: {label}")


def verify_provenance(
    provenance: dict[str, object],
    identities: dict[str, pathlib.Path],
    expected_argv: list[str],
    expected_cwd: pathlib.Path,
    track_dump: pathlib.Path,
) -> None:
    try:
        uuid.UUID(str(provenance["run_id"]))
    except (KeyError, ValueError) as error:
        raise AssertionError("fresh run_id must be a UUID") from error
    start_ns = provenance.get("start_time_ns")
    end_ns = provenance.get("end_time_ns")
    if not isinstance(start_ns, int) or not isinstance(end_ns, int) or start_ns >= end_ns:
        raise AssertionError("invalid observer start/end timestamps")
    if provenance.get("exit_code") != 0:
        raise AssertionError("observed app process did not exit successfully")
    if provenance.get("eos_observed") is not True:
        raise AssertionError("trusted observer did not record EOS")
    device_identity = provenance.get("device_identity")
    required_device_fields = ("vendor", "device", "driver", "bus")
    if not isinstance(device_identity, dict) or any(
        not device_identity.get(field) for field in required_device_fields
    ):
        raise AssertionError("trusted observer did not attest complete device identity")
    if not provenance.get("caps") or not provenance.get("memory_type"):
        raise AssertionError("trusted observer did not attest caps and memory type")
    if provenance.get("argv") != expected_argv:
        raise AssertionError("observed argv does not match the exact app/config command")
    if provenance.get("cwd") != str(expected_cwd.resolve(strict=True)):
        raise AssertionError("observed working directory does not match the config directory")

    recorded_identities = provenance.get("identities")
    if not isinstance(recorded_identities, dict) or set(recorded_identities) != set(identities):
        raise AssertionError("observer identities do not match the required closed set")
    for label, actual_path in identities.items():
        verify_snapshot(label, recorded_identities[label], actual_path)

    verify_snapshot("track_dump", provenance.get("track_dump"), track_dump)
    track_mtime = track_dump.resolve(strict=True).stat().st_mtime_ns
    if track_mtime < start_ns or track_mtime > end_ns:
        raise AssertionError("track dump is stale or outside the observed run interval")
