#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run the real dsexample probe and judge its bytes with the contract oracle."""
import hashlib
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from verify_evidence import evaluate


def file_sha(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def run(exe, plugin_dir, evidence: Path, mode, env):
    proc = subprocess.run(
        [exe, plugin_dir, str(evidence), mode],
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        check=False,
    )
    sys.stdout.write(proc.stdout)
    if proc.stdout.startswith("SKIP:"):
        return None
    if proc.returncode != 0:
        raise SystemExit(proc.returncode)
    payload = json.loads(evidence.read_text())
    pre = Path(str(evidence) + ".pre").read_bytes()
    post = Path(str(evidence) + ".post").read_bytes()
    return payload, pre, post


def main():
    if len(sys.argv) != 4:
        raise SystemExit("usage: test_blur.py <exe> <plugin-dir> <plugin-so>")
    exe, plugin_dir, plugin_so = sys.argv[1:]
    digest = "cd" * 32
    env = os.environ.copy()
    env.update(
        {
            "MAINSTREAM_644_MODEL_SHA256": digest,
            "MAINSTREAM_644_MEDIA_SHA256": digest,
            "MAINSTREAM_644_APP_SHA256": file_sha(Path(exe)),
            "MAINSTREAM_644_CONFIG_SHA256": digest,
            "LC_ALL": "C",
        }
    )
    manifest = {
        "maximum_inside_variance_ratio": 0.35,
        "minimum_inside_mean_abs_delta": 20,
        "maximum_outside_mean_abs_delta": 0.5,
        "memory_type": "system",
        "minimum_detected_boxes": 1,
        "model_sha256": digest,
        "media_sha256": digest,
        "app_sha256": env["MAINSTREAM_644_APP_SHA256"],
        "config_sha256": digest,
    }
    with tempfile.TemporaryDirectory() as tmp:
        blurred = run(exe, plugin_dir, Path(tmp) / "blur.json", "blur", env)
        if blurred is None:
            return
        payload, pre, post = blurred
        if payload.get("plugin_sha256") != file_sha(Path(plugin_so)):
            raise SystemExit("plugin hash does not match the built gstdsexample.so")
        errors = evaluate(payload, pre, post, manifest)
        if errors:
            raise SystemExit("blur probe rejected: " + "; ".join(errors))
        if payload["source_id"] != 3 or payload["frame_num"] != 4:
            raise SystemExit("frame metadata was not taken from the buffer")
        # DS gstdsexample.cpp start(): "does not support blurring while
        # processing full frame" -- full-frame=1 with blur-objects=1 does not start.
        refused = subprocess.run(
            [exe, plugin_dir, str(Path(tmp) / "full.json"), "full"],
            env=env,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            check=False,
        )
        sys.stdout.write(refused.stdout)
        if refused.returncode != 3 or "start_refused full" not in refused.stdout:
            raise SystemExit("full-frame=1 with blur-objects=1 must refuse to start, as DS does")
        if Path(str(Path(tmp) / "full.json") + ".post").exists():
            raise SystemExit("a refused full-frame start still processed a frame")
    print("opencv_blur_probe_blur: ok")


if __name__ == "__main__":
    main()
