#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run one unmodified TAO command and emit the acceptance capture.

Stdout is only the JSON capture. The app's own stdout is parsed here and is
not forwarded. Expected labels, boxes, and coverage are not hardcoded: the
independent oracle in validate_capture.py compares this capture to the manifest.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
MANIFEST_PATH = ROOT / "tests/fixtures/tao_app_suite/manifest.json"
BOX_RE = re.compile(
    r"TAO_APP_SUITE_BOX element=(\S+) frame=(-?\d+) left=(\S+) top=(\S+) right=(\S+) bottom=(\S+)"
)
LABEL_RE = re.compile(r"TAO_APP_SUITE_LABEL element=(\S+) frame=(-?\d+) label=(.*)")
CLASS_RE = re.compile(r"TAO_APP_SUITE_CLASS element=(\S+) frame=(-?\d+) label=(.*)")
SEG_RE = re.compile(r"TAO_APP_SUITE_SEG element=(\S+) frame=(-?\d+) coverage=(\S+)")
MASK_RE = re.compile(r"TAO_APP_SUITE_MASK element=(\S+) frame=(-?\d+) coverage=(\S+)")


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def verify(path: Path, expected: str) -> None:
    if not path.is_file() or digest(path) != expected:
        raise ValueError(f"missing or changed pinned input: {path}")


def kfd_idle() -> bool:
    proc = subprocess.run(["fuser", "/dev/kfd"], capture_output=True, text=True)
    text = f"{proc.stdout or ''}{proc.stderr or ''}".strip()
    return proc.returncode != 0 and text == ""


def first_boxes(lines: list[str]) -> list[list[float]]:
    grouped: dict[tuple[str, str], list[list[float]]] = {}
    order: list[tuple[str, str]] = []
    for line in lines:
        match = BOX_RE.search(line)
        if not match:
            continue
        element, frame, left, top, right, bottom = match.groups()
        key = (element, frame)
        if key not in grouped:
            grouped[key] = []
            order.append(key)
        grouped[key].append([float(left), float(top), float(right), float(bottom)])
    if not order:
        return []
    element = order[0][0]
    frame = next(item[1] for item in order if item[0] == element)
    return grouped[(element, frame)]


def observations_for(oracle: str, lines: list[str]) -> dict:
    labels = [LABEL_RE.search(line).group(3) for line in lines if LABEL_RE.search(line)]
    classes = [CLASS_RE.search(line).group(3) for line in lines if CLASS_RE.search(line)]
    segs = [float(SEG_RE.search(line).group(3)) for line in lines if SEG_RE.search(line)]
    masks = [float(MASK_RE.search(line).group(3)) for line in lines if MASK_RE.search(line)]
    if oracle == "boxes":
        return {"boxes": first_boxes(lines)}
    if oracle == "class_label":
        return {"class_label": labels[0] if labels else None}
    if oracle == "mask_coverage":
        coverage = masks[0] if masks else (segs[0] if segs else None)
        return {"mask_coverage": coverage}
    if oracle == "plate_string":
        return {"plate_string": classes[-1] if classes else None}
    if oracle == "pose_class":
        return {"pose_class": classes[-1] if classes else None}
    if oracle == "ocr_text":
        return {"ocr_text": classes[-1] if classes else None}
    raise ValueError(f"unknown oracle: {oracle}")


def app_env(probe: Path) -> dict[str, str]:
    env = os.environ.copy()
    env.pop("HIP_VISIBLE_DEVICES", None)
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    library = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = "/opt/rocm/lib" + (f":{library}" if library else "")
    env["LD_PRELOAD"] = str(probe)
    env["GST_PLUGIN_PATH"] = str(ROOT / "build/host/gst-plugins")
    python_path = env.get("PYTHONPATH", "")
    env["PYTHONPATH"] = os.pathsep.join(
        [str(ROOT / "build/host"), str(ROOT / "src/bindings"), python_path]
    ).rstrip(os.pathsep)
    registry = ROOT / "build/host"
    registry.mkdir(parents=True, exist_ok=True)
    env["GST_REGISTRY"] = str(registry / "tao_app_suite-registry.bin")
    return env


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--variant", required=True)
    parser.add_argument("command", nargs=argparse.REMAINDER)
    args = parser.parse_args()
    command = args.command
    if command and command[0] == "--":
        command = command[1:]
    if not command:
        print("missing app command", file=sys.stderr)
        return 1
    manifest = json.loads(MANIFEST_PATH.read_text())
    spec = manifest["variants"][args.variant]
    probe = ROOT / manifest["probe"]["path"]
    verify(probe, manifest["probe"]["sha256"])
    if not kfd_idle():
        print("FAIL: /dev/kfd is busy", file=sys.stderr)
        return 1
    os.chdir(ROOT)
    try:
        result = subprocess.run(
            command,
            cwd=ROOT,
            env=app_env(probe),
            capture_output=True,
            text=True,
            timeout=170,
            check=False,
        )
    except subprocess.TimeoutExpired as error:
        print(f"FAIL: app timed out: {error}", file=sys.stderr)
        return 1
    lines = (result.stdout or "").splitlines()
    eos = any("TAO_APP_SUITE_EOS" in line for line in lines)
    if result.returncode != 0 or not eos:
        print(result.stderr[-4000:] if result.stderr else "", file=sys.stderr)
        print(
            f"FAIL: app exit {result.returncode} eos={eos}",
            file=sys.stderr,
        )
        return 1
    capture = {
        "variant": args.variant,
        "eos": True,
        "observations": observations_for(spec["oracle"], lines),
    }
    sys.stdout.write(json.dumps(capture))
    sys.stdout.write("\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
