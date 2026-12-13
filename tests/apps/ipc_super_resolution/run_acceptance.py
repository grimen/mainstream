#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Opt-in real-runtime server/client acceptance; no work before explicit opt-in."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

from test_contract import FRAMES, assert_run


def digest(path: Path) -> str:
    result = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            result.update(chunk)
    return result.hexdigest()


def verify_pins(manifest: dict, files: dict[str, Path]) -> dict[str, str]:
    pins = manifest["acceptance_sha256"]
    if set(pins) != set(files):
        raise RuntimeError("acceptance pin keys do not match required inputs")
    for name, expected in pins.items():
        if not isinstance(expected, str) or not re.fullmatch(r"[0-9a-f]{64}", expected):
            raise RuntimeError(f"missing or unapproved SHA-256 pin for {name}")
    for name, path in files.items():
        if not path.is_file():
            raise RuntimeError(f"missing acceptance input {name}: {path}")
    observed = {name: digest(path) for name, path in files.items()}
    for name, actual in observed.items():
        if actual != pins[name]:
            raise RuntimeError(f"SHA-256 mismatch for {name}: {actual}")
    return observed


def fail(message: str) -> None:
    raise RuntimeError(message)


def kfd_busy() -> bool:
    proc = subprocess.run(["fuser", "/dev/kfd"], capture_output=True, text=True)
    text = (proc.stdout or "") + (proc.stderr or "")
    return any(ch.isdigit() for ch in text)


def gpu_layout() -> tuple[str, str]:
    """Return (client HIP id, server HIP id). Client 0 must be the 7900 XT."""
    sysfs = Path("/sys/class/drm/renderD128/device")
    vendor = (sysfs / "vendor").read_text().strip()
    device = (sysfs / "device").read_text().strip()
    pci = os.path.basename(os.path.realpath(sysfs))
    display = Path("/sys/class/drm/renderD129/device")
    display_device = (display / "device").read_text().strip() if display.is_dir() else ""
    if vendor.lower() != "0x1002" or device.lower() != "0x744c":
        fail(f"renderD128 is not the 7900 XT (vendor={vendor} device={device} pci={pci})")
    if display_device.lower() in ("", "0x744c"):
        fail(f"renderD129 is not a separate display GPU (device={display_device})")
    rocminfo = subprocess.run(
        ["/opt/rocm/bin/rocminfo"], capture_output=True, text=True, check=False
    )
    if rocminfo.returncode != 0:
        fail(f"rocminfo exited {rocminfo.returncode}")
    gpus = []
    for block in rocminfo.stdout.split("*******"):
        if re.search(r"Device Type:\s+GPU\b", block):
            gpus.append(block)
    if not gpus or "gfx1100" not in gpus[0] or "0x744c" not in gpus[0].lower():
        fail("HIP device 0 is not the 7900 XT gfx1100")
    if "780M" in gpus[0] or "gfx1103" in gpus[0]:
        fail("HIP device 0 is the display GPU")
    server_index = None
    for index, block in enumerate(gpus):
        if index == 0:
            continue
        if "0x744c" not in block.lower() and "gfx1100" not in block:
            server_index = index
            break
    if server_index is None:
        fail("no second GPU for the IPC server decoder")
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
                f"server_HIP_VISIBLE_DEVICES={server_index}",
                "server_VA_RENDER=129",
                f"display_device {display_device}",
                gpus[0].strip(),
            ]
        ),
        flush=True,
    )
    return "0", str(server_index)


def rewrite_pgie(text: str) -> str:
    lines = []
    for line in text.splitlines():
        if "model-engine-file:" in line:
            continue
        if "network-mode:" in line:
            lines.append("  network-mode: 0")
        elif "batch-size:" in line:
            lines.append("  batch-size: 1")
        else:
            lines.append(line)
    return "\n".join(lines) + "\n"


def rewrite_sgie(text: str) -> str:
    del text
    return """property:
  gpu-id: 0
  net-scale-factor: 0.00392156862745098
  onnx-file: sgie_standin.onnx
  batch-size: 1
  network-mode: 0
  network-type: 100
  process-mode: 1
  infer-dims: 3;16;16
  output-blob-names: output
  interval: 0
  gie-unique-id: 2
  cluster-mode: 2
"""


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--probe", required=True, type=Path)
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--fixture", required=True, type=Path)
    parser.add_argument("--app", type=Path)
    parser.add_argument("--source-dir", type=Path)
    parser.add_argument("--unixfd", type=Path)
    parser.add_argument("--plugin-dir", type=Path)
    parser.add_argument("--custom-lib", type=Path)
    parser.add_argument("--latency-lib", type=Path)
    parser.add_argument("--sgie-standin", type=Path)
    parser.add_argument("--sr-model", type=Path)
    parser.add_argument("--sr-data", type=Path)
    args = parser.parse_args()
    if os.environ.get("IPC_SUPER_RESOLUTION_AMD_ACCEPTANCE") != "1":
        print("SKIP: set IPC_SUPER_RESOLUTION_AMD_ACCEPTANCE=1 for serial real-runtime SR IPC acceptance")
        return 0

    source = args.source_dir or (
        Path(os.environ["IPC_SUPER_RESOLUTION_APP_WORKDIR"]) if os.environ.get("IPC_SUPER_RESOLUTION_APP_WORKDIR") else None
    )
    app = args.app or (
        Path(os.environ["IPC_SUPER_RESOLUTION_REAL_APP"]) if os.environ.get("IPC_SUPER_RESOLUTION_REAL_APP") else None
    )
    plugin = args.unixfd or (
        Path(os.environ["IPC_SUPER_RESOLUTION_UNIXFD_PLUGIN"])
        if os.environ.get("IPC_SUPER_RESOLUTION_UNIXFD_PLUGIN")
        else None
    )
    plugin_dir = args.plugin_dir or (
        Path(os.environ["IPC_SUPER_RESOLUTION_PLUGIN_DIR"]) if os.environ.get("IPC_SUPER_RESOLUTION_PLUGIN_DIR") else None
    )
    custom = args.custom_lib
    latency = args.latency_lib
    standin = args.sgie_standin
    if source is None or app is None or plugin is None or plugin_dir is None or custom is None:
        fail("acceptance app, source dir, unixfd plugin, plugin dir, and custom lib are required")
    source = source.resolve()
    app = app.resolve()
    plugin = plugin.resolve()
    plugin_dir = plugin_dir.resolve()
    custom = custom.resolve()
    if standin is None:
        standin = source.parents[3] / "tests/fixtures/ipc_super_resolution/sgie_standin.onnx"
    standin = standin.resolve()
    if latency is not None:
        latency = latency.resolve()
    if not source.is_dir() or not args.probe.is_file() or not plugin_dir.is_dir():
        fail("acceptance source dir, built probe, and plugin directory are required")
    files = {
        "real_app": app,
        "sr_custom_lib": custom,
        "super_resolution.onnx": (args.sr_model or source / "super_resolution.onnx").resolve(),
        "super_resolution.onnx.data": (
            args.sr_data or source / "super_resolution.onnx.data"
        ).resolve(),
        "unixfd_plugin": plugin,
        "pgie_config": source / "dsipctest_pgie_config.yml",
        "sgie_config": source / "dsipctest_sgie_config.yml",
        "sr_config": source / "config_videotemplate.yml",
        "sgie_standin": standin,
    }
    manifest = json.loads(args.manifest.read_text())
    hashes = verify_pins(manifest, files)
    if digest(args.fixture) != manifest["fixture"]["sha256"]:
        fail("generated clip SHA-256 mismatch")
    if "super_resolution.onnx" not in files["pgie_config"].read_text():
        fail("PGIE config does not reference the pinned SR model")
    if "resnet18_trafficcamnet_pruned.onnx" not in files["sgie_config"].read_text():
        fail("committed SGIE config no longer names TrafficCamNet")
    print(f"IPC_SUPER_RESOLUTION_INPUT_SHA256 {hashes} fixture={manifest['fixture']['sha256']}", flush=True)
    if not Path("/dev/dri/renderD128").exists() or not Path("/dev/kfd").exists():
        fail("RX 7900 XT render node or /dev/kfd is absent")
    if kfd_busy():
        fail("a KFD process is already using the GPU")
    client_hip, server_hip = gpu_layout()
    if kfd_busy():
        fail("a KFD process is already using the GPU")
    with tempfile.TemporaryDirectory(
        prefix="ipc_super_resolution-", dir=os.environ.get("IPC_SUPER_RESOLUTION_TMP_ROOT")
    ) as temp:
        root = Path(temp)
        work = root / "app"
        (work / "video_template_impl").mkdir(parents=True)
        (work / "latency_serialization").mkdir()
        (work / "super_resolution.onnx").write_bytes(files["super_resolution.onnx"].read_bytes())
        (work / "super_resolution.onnx.data").write_bytes(
            files["super_resolution.onnx.data"].read_bytes()
        )
        (work / "sgie_standin.onnx").write_bytes(standin.read_bytes())
        (work / "config_videotemplate.yml").write_bytes(files["sr_config"].read_bytes())
        (work / "dsipctest_pgie_config.yml").write_text(
            rewrite_pgie(files["pgie_config"].read_text())
        )
        (work / "dsipctest_sgie_config.yml").write_text(
            rewrite_sgie(files["sgie_config"].read_text())
        )
        (work / "video_template_impl/libnvds_vt_impl.so").write_bytes(custom.read_bytes())
        if latency is not None and latency.is_file():
            (work / "latency_serialization/liblatency_serialization.so").write_bytes(
                latency.read_bytes()
            )
        socket = root / "sr.sock"
        env = os.environ.copy()
        env["IPC_SR_PERF_MODE"] = "1"
        env["LD_PRELOAD"] = str(args.probe.resolve())
        env["IPC_SUPER_RESOLUTION_UNIXFD_PLUGIN"] = str(plugin)
        env["GST_PLUGIN_PATH"] = str(plugin_dir)
        env["GST_REGISTRY"] = str(root / "registry.bin")
        env["MAINSTREAM_CPU_NVMM_ALIAS"] = "1"
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        lib = "/opt/rocm/lib"
        previous = env.get("LD_LIBRARY_PATH", "")
        env["LD_LIBRARY_PATH"] = lib if not previous else lib + ":" + previous
        server_env = env.copy()
        server_env["HIP_VISIBLE_DEVICES"] = server_hip
        server_env["MAINSTREAM_VA_RENDER_DEVICE"] = "129"
        # The alias skips VA decode. The server must keep a 780M surface so
        # export sends a DMA-BUF. The client keeps the alias as a host fallback.
        server_env.pop("MAINSTREAM_CPU_NVMM_ALIAS", None)
        client_env = env.copy()
        client_env["HIP_VISIBLE_DEVICES"] = client_hip
        client_env.pop("MAINSTREAM_VA_RENDER_DEVICE", None)
        server_command = [str(app), "server", args.fixture.resolve().as_uri(), str(socket)]
        client_command = [str(app), "client", str(socket)]
        server_log_path = root / "server.log"
        client_log_path = root / "client.log"
        server_handle = server_log_path.open("w")
        server = subprocess.Popen(
            server_command,
            cwd=work,
            env=server_env,
            text=True,
            stdout=server_handle,
            stderr=subprocess.STDOUT,
        )
        try:
            for _ in range(300):
                if socket.exists() or server.poll() is not None:
                    break
                time.sleep(0.1)
            if not socket.exists():
                server_handle.flush()
                raise RuntimeError(
                    "server did not create isolated Unix socket\n" + server_log_path.read_text()
                )
            with client_log_path.open("w") as client_handle:
                client = subprocess.Popen(
                    client_command,
                    cwd=work,
                    env=client_env,
                    text=True,
                    stdout=client_handle,
                    stderr=subprocess.STDOUT,
                )
                try:
                    # The oracle needs FRAMES super-resolved frames out of the
                    # client's nvdsosd, not just FRAMES received ones; the
                    # first frame waits for the inference engines to build.
                    last = f"IPC_SUPER_RESOLUTION_SR frame={FRAMES - 1} "
                    for _ in range(1800):
                        if client.poll() is not None:
                            break
                        time.sleep(0.1)
                        if last in client_log_path.read_text():
                            client.send_signal(signal.SIGINT)
                            break
                    client.wait(timeout=30)
                finally:
                    if client.poll() is None:
                        client.terminate()
                        client.wait(timeout=5)
            try:
                server.wait(timeout=60)
            except subprocess.TimeoutExpired:
                server.terminate()
                server.wait(timeout=5)
            server_handle.close()
            server_log = server_log_path.read_text()
            client_log = client_log_path.read_text()
            print(
                f"server_command={' '.join(server_command)} "
                f"HIP_VISIBLE_DEVICES={server_hip} exit={server.returncode}\n{server_log}"
            )
            print(
                f"client_command={' '.join(client_command)} "
                f"HIP_VISIBLE_DEVICES={client_hip} exit={client.returncode}\n{client_log}"
            )
            if client.returncode or server.returncode not in (0, -15):
                raise RuntimeError("server or client failed")
            assert_run(server_log, client_log)
        finally:
            if not server_handle.closed:
                server_handle.close()
            if server.poll() is None:
                server.terminate()
                try:
                    server.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    server.kill()
                    server.wait()
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (AssertionError, RuntimeError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        raise SystemExit(1)
