#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Offline checks for scripts/fetch-datasets.sh, against a file:// mirror."""

import hashlib
import os
import re
import shutil
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "scripts/fetch-datasets.sh"


def run(script, mirror, *args):
    env = os.environ | {"MAINSTREAM_DATASETS_URL": mirror.as_uri()}
    return subprocess.run(["sh", str(script), *args], env=env, capture_output=True, text=True)


def main():
    text = SCRIPT.read_text()
    path = re.search(r"^NUSCENES_PATH=(.+)$", text, re.M).group(1)
    pinned = re.search(r"^NUSCENES_SHA256=([0-9a-f]{64})$", text, re.M).group(1)
    assert re.search(r"NVIDIA/DeepStream/[0-9a-f]{40}\}", text), (
        "the source must be a pinned commit"
    )

    with tempfile.TemporaryDirectory() as tmp:
        repo, mirror = Path(tmp, "repo"), Path(tmp, "mirror")
        script = repo / "scripts/fetch-datasets.sh"
        script.parent.mkdir(parents=True)
        shutil.copy(SCRIPT, script)
        served, dest = mirror / path, repo / path
        served.parent.mkdir(parents=True)

        result = run(script, mirror, "nuscenes")
        assert result.returncode != 0, "a missing file must fail"
        assert "download failed" in result.stderr

        served.write_bytes(b"not the dataset")
        dest.write_bytes(b"what was here before")
        result = run(script, mirror, "nuscenes")
        assert result.returncode != 0, "a wrong SHA-256 must fail"
        assert "SHA-256 mismatch" in result.stderr
        assert dest.read_bytes() == b"what was here before"
        assert [p.name for p in dest.parent.iterdir()] == [dest.name], "partial file left behind"

        script.write_text(text.replace(pinned, hashlib.sha256(served.read_bytes()).hexdigest()))
        result = run(script, mirror, "nuscenes")
        assert result.returncode == 0, result.stderr
        assert "non-commercial" in result.stdout
        assert dest.read_bytes() == served.read_bytes()

        served.unlink()
        assert run(script, mirror, "nuscenes").returncode == 0, "a matching file must be kept"
        assert run(script, mirror, "unknown").returncode == 2
    print("PASS: dataset downloads are pinned, checked, and atomic")


if __name__ == "__main__":
    main()
