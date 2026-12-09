#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run deepstream-app -c <committed config> and join its ensemble lines.

The trace is parsed from TRITON_ENSEMBLE_BATCH / TRITON_ENSEMBLE_JOIN and the app EOS line.
This process does not call ONNX Runtime and does not invent labels or counts.
"""

from __future__ import annotations

import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path


JOIN_RE = re.compile(
    r"^TRITON_ENSEMBLE_JOIN stream=(-?\d+) count=(-?\d+) "
    r"vehicle_make=(\S*) vehicle_make_score=(\S+) "
    r"vehicle_type=(\S*) vehicle_type_score=(\S+)\s*$"
)


def kfd_busy() -> bool:
    proc = subprocess.run(["fuser", "/dev/kfd"], capture_output=True, text=True)
    text = (proc.stdout or "") + (proc.stderr or "")
    return any(ch.isdigit() for ch in text)


def gpu_identity() -> None:
    sysfs = Path("/sys/class/drm/renderD128/device")
    vendor = (sysfs / "vendor").read_text().strip()
    device = (sysfs / "device").read_text().strip()
    pci = os.path.basename(os.path.realpath(sysfs))
    display = Path("/sys/class/drm/renderD129/device")
    display_device = (display / "device").read_text().strip() if display.is_dir() else ""
    if vendor.lower() != "0x1002" or device.lower() != "0x744c":
        raise RuntimeError(f"renderD128 is not the 7900 XT (vendor={vendor} device={device} pci={pci})")
    if display_device.lower() in ("", "0x744c"):
        raise RuntimeError(f"renderD129 is not a separate display GPU (device={display_device})")
    rocminfo_env = os.environ.copy()
    rocminfo_env.pop("HIP_VISIBLE_DEVICES", None)
    rocminfo = subprocess.run(
        ["/opt/rocm/bin/rocminfo"], capture_output=True, text=True, check=False, env=rocminfo_env
    )
    if rocminfo.returncode != 0:
        raise RuntimeError(f"rocminfo exited {rocminfo.returncode}")
    gpus = [block for block in rocminfo.stdout.split("*******") if re.search(r"Device Type:\s+GPU\b", block)]
    if not gpus or "gfx1100" not in gpus[0] or "0x744c" not in gpus[0].lower():
        raise RuntimeError("HIP device 0 is not the 7900 XT gfx1100")
    if "780M" in gpus[0] or "gfx1103" in gpus[0]:
        raise RuntimeError("HIP device 0 is the display GPU")
    print(
        "\n".join(
            [
                "HIP_VISIBLE_DEVICES=0",
                "renderD128",
                f"vendor {vendor}",
                f"device {device}",
                f"pci {pci}",
                "1002:744C",
                "Device Type: GPU",
                "gfx1100",
                "Chip ID: 0x744c",
                f"display_device {display_device}",
            ]
        ),
        flush=True,
    )


def parse_events(text: str) -> dict:
    batches: list[dict] = []
    current: list[dict] | None = None
    for line in text.splitlines():
        if line.startswith("TRITON_ENSEMBLE_BATCH"):
            current = []
            batches.append({"requests": current})
            continue
        match = JOIN_RE.match(line)
        if not match:
            continue
        if current is None:
            current = []
            batches.append({"requests": current})
        current.append(
            {
                "stream_id": int(match.group(1)),
                "count": int(match.group(2)),
                "vehicle_make": match.group(3),
                "vehicle_make_score": float(match.group(4)),
                "vehicle_type": match.group(5),
                "vehicle_type_score": float(match.group(6)),
            }
        )
    return {
        "origin": "deepstream-app:TritonBackendEnsemble",
        "batches": batches,
        "eos": "Received EOS" in text,
    }


def main() -> int:
    if len(sys.argv) != 5 or sys.argv[2] != "-c":
        print("usage: observe_ensemble.py <deepstream-app> -c <config> <trace.json>", file=sys.stderr)
        return 2
    app, config, trace_path = sys.argv[1], sys.argv[3], sys.argv[4]
    if Path(trace_path).exists():
        print("trace output path already exists", file=sys.stderr)
        return 2
    required = (
        "TRITON_ENSEMBLE_MEDIA",
        "TRITON_ENSEMBLE_PRIMARY_MODEL",
        "TRITON_ENSEMBLE_VEHICLE_MAKE_MODEL",
        "TRITON_ENSEMBLE_VEHICLE_TYPE_MODEL",
        "TRITON_ENSEMBLE_BACKEND_SO",
        "TRITON_ENSEMBLE_PROCESSOR_SO",
        "TRITON_ENSEMBLE_PLUGIN_DIR",
        "MAINSTREAM_MXR_CACHE",
    )
    missing = [name for name in required if not os.environ.get(name)]
    if missing:
        print("missing " + ", ".join(missing), file=sys.stderr)
        return 2
    if kfd_busy():
        print("/dev/kfd is busy before ensemble acceptance", file=sys.stderr)
        return 1
    gpu_identity()
    if kfd_busy():
        print("/dev/kfd stayed busy after rocminfo", file=sys.stderr)
        return 1
    with tempfile.TemporaryDirectory(prefix="triton_ensemble-") as temporary:
        root = Path(temporary) / "sample-root"
        media = root / "samples" / "streams" / "sample_1080p_h264.mp4"
        media.parent.mkdir(parents=True)
        media.symlink_to(Path(os.environ["TRITON_ENSEMBLE_MEDIA"]).resolve())
        env = os.environ.copy()
        env.pop("HIP_VISIBLE_DEVICES", None)
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["MAINSTREAM_SAMPLE_ROOT"] = str(root)
        env["GST_REGISTRY"] = str(Path(temporary) / "registry.bin")
        env["GST_PLUGIN_PATH"] = os.environ["TRITON_ENSEMBLE_PLUGIN_DIR"]
        env["LD_LIBRARY_PATH"] = "/opt/rocm/lib:" + env.get("LD_LIBRARY_PATH", "")
        env["LC_ALL"] = "C"
        command = ["timeout", "-k", "20", "600", app, "-c", config]
        completed = subprocess.run(command, env=env, capture_output=True, text=True)
        output = (completed.stdout or "") + (completed.stderr or "")
        sys.stdout.write(completed.stdout or "")
        sys.stderr.write(completed.stderr or "")
        failed = completed.returncode != 0 or "Received EOS" not in output
        failed = failed or "ERROR from element" in output or "ASSERT(" in output
        if failed:
            print(f"ensemble app failed exit={completed.returncode}", file=sys.stderr)
            return 1
        capture = parse_events(output)
        Path(trace_path).write_text(json.dumps(capture))
    if kfd_busy():
        print("/dev/kfd stayed busy after the ensemble app exited", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, RuntimeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
