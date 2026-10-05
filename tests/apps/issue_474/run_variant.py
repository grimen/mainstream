"""Fail-closed TAO variant launcher; AMD acceptance requires pinned fixtures."""

import argparse
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

from validate_capture import validate_capture, validate_manifest

ROOT = Path(__file__).resolve().parents[3]
MANIFEST = ROOT / "tests/fixtures/issue_474/manifest.json"


def verify_file(path, digest):
    target = Path(path)
    if not target.is_file() or hashlib.sha256(target.read_bytes()).hexdigest() != digest:
        raise ValueError(f"missing or changed pinned input: {path}")


def run(name):
    os.chdir(ROOT)
    manifest = json.loads(MANIFEST.read_text())
    validate_manifest(manifest)
    spec = manifest["variants"].get(name)
    if spec is None:
        raise ValueError(f"unknown variant: {name}")
    if os.environ.get("TAO474_AMD_ACCEPT") != "1":
        print(f"SKIP {name}: AMD app execution is deferred by packet 474 CPU-only draft")
        return 77
    if spec["status"] == "open_backend_absent":
        print(f"SKIP {name}: open nvOCDR backend is absent")
        return 77
    validate_manifest(manifest, require_shipped=True)
    model = next(m for m in manifest["models"] if m["id"] == spec["model_id"])
    verify_file(manifest["media"]["path"], manifest["media"]["sha256"])
    verify_file(model["path"], model["sha256"])
    verify_file(ROOT / spec["source"], spec["source_sha256"])
    verify_file(spec["config_path"], spec["config_sha256"])
    verify_file(manifest["observer"]["path"], manifest["observer"]["sha256"])
    verify_file(manifest["probe"]["path"], manifest["probe"]["sha256"])
    for item in spec.get("inputs") or []:
        verify_file(item["path"], item["sha256"])
    # The pinned observer must execute the unmodified app command and emit a JSON capture.
    # No shell expansion is permitted; the capture is validated by the independent oracle.
    result = subprocess.run(
        [manifest["observer"]["path"], "--variant", name, "--", *spec["command"]],
        check=True,
        capture_output=True,
        text=True,
        timeout=180,
        cwd=ROOT,
    )
    validate_capture(manifest, name, json.loads(result.stdout))
    print(f"PASS {name}: output and EOS")
    return 0


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--variant", required=True)
    args = parser.parse_args()
    try:
        return run(args.variant)
    except (
        ValueError,
        KeyError,
        OSError,
        subprocess.SubprocessError,
        json.JSONDecodeError,
    ) as error:
        print(f"FAIL {args.variant}: {error}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    raise SystemExit(main())
