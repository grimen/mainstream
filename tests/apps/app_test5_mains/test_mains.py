#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run the unmodified deepstream-app and deepstream-test5 mains to EOS.

The binaries must be the NVIDIA sources
src/apps/sample_apps/deepstream-app/deepstream_app_main.c and
src/apps/sample_apps/deepstream-test5/deepstream_test5_app_main.c.
mainstream_app is not a passing binary. Decode must use the RX 7900 XT
(renderD128, PCI 0x744c). HIP_VISIBLE_DEVICES=0 is set only on the app child.
"""

from __future__ import annotations

import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
APP_BIN_NAME = "deepstream-app-nvidia"
TEST5_BIN_NAME = "deepstream-test5-nvidia"
APP_MARK = "Nvidia DeepStream Demo"
TEST5_MARK = "Nvidia DeepStream Test5"
EOS_MARK = "Received EOS. Exiting"
HIP_RE = re.compile(
    r"APP_TEST5_MAINS_HIP name=(.*) arch=(\S+) pciDeviceID=(0x[0-9a-fA-F]+) "
    r"integrated=(\d+) device=(\d+)"
)
DECODER_RE = re.compile(r"selected decoder backend (\S+)")


def fail(message: str) -> None:
    print(f"FAIL: {message}", flush=True)
    raise SystemExit(1)


def run(command: list[str], **kwargs) -> subprocess.CompletedProcess:
    return subprocess.run(command, check=False, text=True, **kwargs)


def assert_host_gpu() -> None:
    os.environ.pop("HIP_VISIBLE_DEVICES", None)
    node = Path("/sys/class/drm/renderD128/device")
    if not Path("/dev/dri/renderD128").exists() or not node.is_dir():
        fail("renderD128 is not present; the 7900 XT path cannot run")
    vendor = (node / "vendor").read_text().strip().lower()
    device = (node / "device").read_text().strip().lower()
    print(f"GPU pci vendor={vendor} device={device} renderD128", flush=True)
    if vendor != "0x1002" or device != "0x744c":
        fail(f"renderD128 is {vendor}:{device}, want 0x1002:0x744c")


def binary_text(path: Path) -> str:
    data = path.read_bytes()
    return data.decode("latin1", errors="ignore")


def reject_mainstream(path: Path, label: str) -> None:
    text = binary_text(path)
    if "mainstream_app_run" in text or "DeepStream-compatible reference app" in text:
        fail(f"{label} is mainstream_app, not the NVIDIA main")
    if "mainstream_app_run_opts" in text:
        fail(f"{label} links mainstream_app_run_opts")


def find_binary(build: Path, name: str) -> Path | None:
    candidates = [
        build / name,
        build / "tests" / "apps" / "app_test5_mains" / name,
    ]
    for path in candidates:
        if path.is_file() and os.access(path, os.X_OK):
            return path
    return None


def write_clip(path: Path) -> None:
    # 4:2:0 from the 7900's vah264enc. A 4:4:4 x264 stream makes nvv4l2decoder
    # reject vah264dec and fall through to avdec.
    command = [
        "gst-launch-1.0",
        "-q",
        "videotestsrc",
        "num-buffers=16",
        "pattern=ball",
        "!",
        "video/x-raw,format=NV12,width=320,height=240,framerate=15/1",
        "!",
        "vah264enc",
        "!",
        "h264parse",
        "!",
        "qtmux",
        "!",
        "filesink",
        f"location={path}",
    ]
    result = run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if result.returncode != 0 or not path.is_file() or path.stat().st_size == 0:
        fail(f"could not write the finite clip: {result.stdout}")


def write_config(path: Path, uri: str) -> None:
    path.write_text(
        "\n".join(
            [
                "[application]",
                "enable-perf-measurement=0",
                "",
                "[tiled-display]",
                "enable=0",
                "rows=1",
                "columns=1",
                "width=320",
                "height=240",
                "gpu-id=0",
                "",
                "[source0]",
                "enable=1",
                "type=2",
                f"uri={uri}",
                "gpu-id=0",
                "",
                "[streammux]",
                "batch-size=1",
                "width=320",
                "height=240",
                "batched-push-timeout=40000",
                "live-source=0",
                "gpu-id=0",
                "",
                "[primary-gie]",
                "enable=0",
                "gpu-id=0",
                "",
                "[tracker]",
                "enable=0",
                "",
                "[osd]",
                "enable=1",
                "gpu-id=0",
                "",
                "[sink0]",
                "enable=1",
                "type=1",
                "sync=0",
                "gpu-id=0",
                "",
                "[tests]",
                "file-loop=0",
                "",
            ]
        )
    )


def child_env(build: Path) -> dict[str, str]:
    env = os.environ.copy()
    env.pop("HIP_VISIBLE_DEVICES", None)
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_VA_RENDER_DEVICE"] = "128"
    plugins = build / "gst-plugins"
    env["GST_PLUGIN_PATH"] = str(plugins)
    env["GST_REGISTRY"] = str(build / "gst-registry-757.bin")
    env["GST_DEBUG"] = "nvv4l2decoder:4"
    env["GST_DEBUG_NO_COLOR"] = "1"
    return env


def check_run(label: str, output: str, returncode: int) -> None:
    print(f"----- {label} exit={returncode} -----", flush=True)
    if returncode != 0:
        fail(f"{label} exited {returncode}")
    if EOS_MARK not in output:
        fail(f"{label} did not reach EOS")
    if "App run failed" in output:
        fail(f"{label} printed App run failed")
    if "App run successful" not in output:
        fail(f"{label} did not print App run successful")
    hips = HIP_RE.findall(output)
    if not hips:
        fail(f"{label} did not query the HIP device")
    for name, arch, pci, integrated, device in hips:
        print(
            f"{label} HIP name={name.strip()} arch={arch} pci={pci} "
            f"integrated={integrated} device={device}",
            flush=True,
        )
        if "7900 XT" not in name or arch != "gfx1100" or integrated != "0" or device != "0":
            fail(f"{label} HIP device is not the discrete 7900 XT")
        if int(pci, 16) != 0x744C:
            fail(f"{label} HIP pciDeviceID {pci} is not 0x744c")
    decoders = DECODER_RE.findall(output)
    print(f"{label} decoders={decoders}", flush=True)
    if not decoders:
        fail(f"{label} did not select a decoder")
    if any(not (name == "vah264dec" or name.startswith("varenderD128")) for name in decoders):
        fail(f"{label} decoder was not the 7900 XT VA backend: {decoders}")
    print(f"{label} EOS on the 7900 XT", flush=True)


def run_app(label: str, binary: Path, config: Path, build: Path) -> None:
    result = run(
        [str(binary), "-c", str(config)],
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        env=child_env(build),
        stdin=subprocess.DEVNULL,
        timeout=180,
    )
    sys.stdout.write(result.stdout)
    check_run(label, result.stdout, result.returncode)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    args = parser.parse_args()
    build = args.build.resolve()
    assert_host_gpu()

    app = find_binary(build, APP_BIN_NAME)
    test5 = find_binary(build, TEST5_BIN_NAME)
    if app is None or test5 is None:
        rewrite = ROOT / "src/apps/mainstream-app/CMakeLists.txt"
        rewrite_text = rewrite.read_text() if rewrite.is_file() else ""
        print("NVIDIA deepstream_app_main.c did not run to EOS", flush=True)
        print("NVIDIA deepstream_test5_app_main.c did not run to EOS", flush=True)
        print(f"missing app binary: {app}", flush=True)
        print(f"missing test5 binary: {test5}", flush=True)
        if "mainstream_app" in rewrite_text and "deepstream_app_main.c" in rewrite_text:
            print(
                "mainstream_app is still the deepstream-app test binary "
                "(src/apps/mainstream-app/deepstream_app_main.c)",
                flush=True,
            )
        fail("upstream mains are not the test binaries")

    reject_mainstream(app, "deepstream-app")
    reject_mainstream(test5, "deepstream-test5")
    app_text = binary_text(app)
    test5_text = binary_text(test5)
    if APP_MARK not in app_text:
        fail("deepstream-app binary is not deepstream_app_main.c")
    if TEST5_MARK not in test5_text:
        fail("deepstream-test5 binary is not deepstream_test5_app_main.c")
    if TEST5_MARK in app_text:
        fail("deepstream-app binary includes the test5 main")
    if APP_MARK in test5_text:
        fail("deepstream-test5 binary includes the deepstream-app main")

    with tempfile.TemporaryDirectory(prefix="app_test5_mains-") as tmp:
        work = Path(tmp)
        clip = work / "clip.mp4"
        config = work / "app.txt"
        write_clip(clip)
        write_config(config, clip.resolve().as_uri())
        run_app("deepstream-app", app, config, build)
        run_app("deepstream-test5", test5, config, build)
    print("APP_TEST5_MAINS_NVIDIA_MAINS_EOS", flush=True)


if __name__ == "__main__":
    try:
        main()
    except subprocess.TimeoutExpired as exc:
        fail(f"app timed out: {exc.cmd}")
