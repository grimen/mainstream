#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""'s verifier rejects stale, mismatched, and non-finite tracker-3d evidence."""

from __future__ import annotations

import json
import os
import pathlib
import sys
import tempfile
import unittest
import uuid


HERE = pathlib.Path(__file__).resolve().parent
VERIFIER = HERE.parents[0] / "tracker_3d"
sys.path.insert(0, str(VERIFIER))

from provenance import snapshot, verify_provenance  # noqa: E402
from track_dump_oracle import verify  # noqa: E402


def repo() -> pathlib.Path:
    env = os.environ.get("TRACKER_3D_UNBLOCK_REPO")
    if env:
        return pathlib.Path(env)
    return HERE.parents[2]


def write(path: pathlib.Path, text: str) -> None:
    path.write_text(text)
    path.chmod(0o644)


class OracleContract(unittest.TestCase):
    def test_shipped_fixtures(self) -> None:
        fixture = repo() / "tests/fixtures/tracker_3d"
        verify(fixture / "valid-track-dump.txt", 3, 3)
        with self.assertRaises(AssertionError):
            verify(fixture / "invalid-nonfinite.txt", 3, 3)
        with self.assertRaises(AssertionError):
            verify(fixture / "invalid-2d-only.txt", 3, 3)
        with self.assertRaises(AssertionError):
            verify(fixture / "invalid-ephemeral-ids.txt", 3, 3)

    def test_empty_dump_fails(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            dump = pathlib.Path(tmp) / "track_dump_0.txt"
            write(dump, "")
            with self.assertRaises(AssertionError):
                verify(dump, 3, 3)


class ProvenanceContract(unittest.TestCase):
    def fresh(self, tmp: pathlib.Path) -> tuple[dict, dict[str, pathlib.Path], list[str], pathlib.Path, pathlib.Path]:
        app = tmp / "deepstream-app"
        observer = tmp / "observer.py"
        config = tmp / "cfg" / "deepstream_app_source1_3d_tracking.txt"
        model = tmp / "model.onnx"
        dump = tmp / "cfg" / "track_dump_0.txt"
        config.parent.mkdir()
        write(app, "app")
        write(observer, "observer")
        write(config, "config")
        write(model, "model")
        write(dump, "1,7,10,20,30,40,0.9,1,2,-1,0,2,0.8,25,60,1|2|3|4|5|6\n" * 3)
        mtime = dump.stat().st_mtime_ns
        identities = {
            "app_binary": app,
            "observer": observer,
            "model:reid_tlt": model,
        }
        argv = [str(app.resolve()), "-c", str(config.resolve())]
        provenance = {
            "schema": "tracker-3d-observer-v1",
            "run_id": str(uuid.uuid4()),
            "start_time_ns": mtime - 10,
            "end_time_ns": mtime + 10,
            "exit_code": 0,
            "eos_observed": True,
            "device_identity": {
                "vendor": "0x1002",
                "device": "0x744c",
                "driver": "amdgpu",
                "bus": "0000:03:00.0",
            },
            "caps": "video/x-raw(memory:NVMM)",
            "memory_type": "memory:NVMM",
            "argv": argv,
            "cwd": str(config.parent.resolve()),
            "identities": {label: snapshot(path) for label, path in identities.items()},
            "track_dump": snapshot(dump),
        }
        return provenance, identities, argv, config.parent, dump

    def test_fresh_record_passes(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            provenance, identities, argv, cwd, dump = self.fresh(pathlib.Path(tmp))
            verify_provenance(provenance, identities, argv, cwd, dump)

    def test_missing_hash_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            provenance, identities, argv, cwd, dump = self.fresh(pathlib.Path(tmp))
            provenance["identities"]["model:reid_tlt"]["sha256"] = "0" * 64
            with self.assertRaises(AssertionError):
                verify_provenance(provenance, identities, argv, cwd, dump)

    def test_dump_predating_the_run_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            provenance, identities, argv, cwd, dump = self.fresh(pathlib.Path(tmp))
            provenance["start_time_ns"] = dump.stat().st_mtime_ns + 1
            provenance["end_time_ns"] = provenance["start_time_ns"] + 10
            with self.assertRaises(AssertionError):
                verify_provenance(provenance, identities, argv, cwd, dump)

    def test_wrong_directory_and_command_are_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            provenance, identities, argv, cwd, dump = self.fresh(pathlib.Path(tmp))
            wrong_dir = dict(provenance)
            wrong_dir["cwd"] = str(cwd.parent)
            with self.assertRaises(AssertionError):
                verify_provenance(wrong_dir, identities, argv, cwd, dump)
            wrong_cmd = json.loads(json.dumps(provenance))
            wrong_cmd["argv"] = ["other", "-c", argv[2]]
            with self.assertRaises(AssertionError):
                verify_provenance(wrong_cmd, identities, argv, cwd, dump)

    def test_incomplete_identity_is_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            provenance, identities, argv, cwd, dump = self.fresh(pathlib.Path(tmp))
            provenance["device_identity"]["device"] = ""
            with self.assertRaises(AssertionError):
                verify_provenance(provenance, identities, argv, cwd, dump)
            provenance["device_identity"]["device"] = "0x744c"
            provenance["caps"] = ""
            with self.assertRaises(AssertionError):
                verify_provenance(provenance, identities, argv, cwd, dump)


if __name__ == "__main__":
    unittest.main()
