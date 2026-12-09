#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Opt-in real-runtime AMD acceptance for the unchanged lidar app."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

from test_contract import assert_run


def required_file_dir(name: str) -> Path:
    value = os.environ.get(name)
    if not value:
        raise RuntimeError(f"{name} is required for AMD acceptance")
    path = Path(value).resolve()
    if not path.is_dir():
        raise RuntimeError(f"{name} is not a directory: {path}")
    return path


def required_file(name: str) -> Path:
    value = os.environ.get(name)
    if not value:
        raise RuntimeError(f"{name} is required for AMD acceptance")
    path = Path(value).resolve()
    if not path.is_file():
        raise RuntimeError(f"{name} is not a file: {path}")
    return path


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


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


def verify_pins(manifest: dict, files: dict[str, Path]) -> dict[str, str]:
    pins = manifest["acceptance_sha256"]
    if set(pins) != set(files):
        raise RuntimeError("acceptance hash pin keys do not match required inputs")
    for name, expected in pins.items():
        if not isinstance(expected, str) or not re.fullmatch(r"[0-9a-f]{64}", expected):
            raise RuntimeError(f"unapproved or missing SHA-256 pin for {name}")
    observed = {name: sha256(path) for name, path in files.items()}
    for name, actual in observed.items():
        if actual != pins[name]:
            raise RuntimeError(f"SHA-256 mismatch for {name}: {actual}")
    return observed


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--probe", type=Path, required=True)
    parser.add_argument("--manifest", type=Path, required=True)
    args = parser.parse_args()
    if os.environ.get("LIDAR_INFERENCE_AMD_ACCEPTANCE") != "1":
        print("SKIP: set LIDAR_INFERENCE_AMD_ACCEPTANCE=1 for serial real-runtime lidar acceptance")
        return 0

    app = required_file("LIDAR_INFERENCE_REAL_APP")
    config = required_file("LIDAR_INFERENCE_ACCEPTANCE_CONFIG")
    data_list = required_file("LIDAR_INFERENCE_DATA_LIST")
    model = required_file("LIDAR_INFERENCE_POINTPILLARS_ONNX")
    probe = args.probe.resolve()
    if not probe.is_file():
        raise RuntimeError(f"probe is not built: {probe}")
    config_text = config.read_text()
    if not all(
        token in config_text
        for token in (
            "type: ds3d::dataloader",
            "type: ds3d::datafilter",
            "ds3d/datamap",
            "file_loop: False",
            "points_num: 204800",
            "libnvds_lidarfileread.so",
        )
    ):
        raise RuntimeError("acceptance config must retain the shipped dataloader/filter contract")
    if data_list.name not in config_text or model.name not in config_text:
        raise RuntimeError("acceptance config must reference the supplied data list and ONNX model")
    entries = re.findall(r"^\s*-\s*\d+:\s*(\S+\.bin)\s*$", data_list.read_text(), re.M)
    if [Path(p).name for p in entries] != ["102.bin", "103.bin"]:
        raise RuntimeError("data list must reference shipped 102.bin and 103.bin in order")
    clouds = []
    for entry in entries:
        path = Path(entry)
        if not path.is_absolute():
            path = data_list.parent / path
        clouds.append(path.resolve())
    if not all(path.is_file() for path in clouds):
        raise RuntimeError("both shipped point-cloud files are required")
    manifest = json.loads(args.manifest.read_text())
    files = {
        "config": config,
        "data_list": data_list,
        "102.bin": clouds[0],
        "103.bin": clouds[1],
        "pointpillars.onnx": model,
    }
    hashes = verify_pins(manifest, files)
    print(f"LIDAR_INFERENCE_INPUT_SHA256 {hashes} app={sha256(app)}", flush=True)
    plugin_dir = required_file_dir("LIDAR_INFERENCE_PLUGIN_DIR")
    loader_dir = required_file_dir("LIDAR_INFERENCE_LOADER_DIR")
    if kfd_busy():
        raise RuntimeError("/dev/kfd is busy before lidar acceptance")
    gpu_identity()
    if kfd_busy():
        raise RuntimeError("/dev/kfd stayed busy after rocminfo")
    with tempfile.TemporaryDirectory(prefix="lidar_inference-") as temporary:
        env = os.environ.copy()
        env.pop("HIP_VISIBLE_DEVICES", None)
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["LD_PRELOAD"] = str(probe)
        env["GST_REGISTRY"] = str(Path(temporary) / "registry.bin")
        env["GST_PLUGIN_PATH"] = str(plugin_dir)
        env["LD_LIBRARY_PATH"] = str(loader_dir) + ":/opt/rocm/lib:" + env.get("LD_LIBRARY_PATH", "")
        env["LC_ALL"] = "C"
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        command = ["timeout", "-k", "5", "900", str(app), "-c", str(config)]
        result = subprocess.run(command, cwd=temporary, env=env, capture_output=True, text=True)
        output = result.stdout + result.stderr
        print(f"command={' '.join(command)} exit={result.returncode}\n{output}")
        if kfd_busy():
            raise RuntimeError("/dev/kfd stayed busy after the lidar app exited")
        if result.returncode:
            raise RuntimeError(f"unmodified app failed with exit {result.returncode}")
        assert_run(output)
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, RuntimeError) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
