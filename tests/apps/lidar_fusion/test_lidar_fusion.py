#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""The unmodified lidar sensor-fusion app runs through Mainstream.

The stock sources are compiled and launched with the stock single-batch v2x
yaml. A missing DS3D custom lib, a skip, or exit 77 is a failure.
HIP_VISIBLE_DEVICES and MAINSTREAM_VA_RENDER_DEVICE are set only on the app.
"""

from __future__ import annotations

import argparse
import os
import re
import select
import shlex
import signal
import subprocess
import sys
import tempfile
import time
from pathlib import Path

MARKER = "LIDAR_FUSION_LIDAR"
HIP_LINE = (
    "MAINSTREAM_HIP name=AMD Radeon RX 7900 XT arch=gfx1100 "
    "pciDeviceID=0x744c integrated=0 device=0"
)
APP_REL = Path("src/apps/sample_apps/deepstream-3d-lidar-sensor-fusion")
CONFIG = "ds3d_lidar_video_sensor_v2x_fusion_single_batch.yml"
CUSTOM_LIB = re.compile(r"custom_(?:preprocess_)?lib_path:\s*(\S+)")
SOURCES = (
    "deepstream_3d_lidar_sensor_fusion_main.cpp",
    "deepstream_3d_sensor_fusion.cpp",
)
STOCK = SOURCES + ("deepstream_3d_sensor_fusion.hpp", CONFIG)
# Link flags the build's static archives need outside CMake (--coverage in a
# coverage build, so __gcov_init resolves). Set by CTest.
ARCHIVE_LDFLAGS = os.environ.get("MAINSTREAM_ARCHIVE_LDFLAGS", "").split()


def fail(message: str) -> None:
    print(f"FAIL: {message}", file=sys.stderr)
    raise SystemExit(1)


def assert_render_node() -> None:
    device = Path("/sys/class/drm/renderD128/device")
    try:
        vendor = int((device / "vendor").read_text().strip(), 16)
        pci = int((device / "device").read_text().strip(), 16)
    except OSError as exc:
        fail(f"renderD128 is not the RX 7900 XT: {exc}")
    if vendor != 0x1002 or pci != 0x744C:
        fail(f"renderD128 is {vendor:#x}:{pci:#x}, want 1002:744c")


def assert_stock(repo: Path) -> None:
    paths = [str(APP_REL / name) for name in STOCK]
    diff = subprocess.run(
        ["git", "-C", str(repo), "diff", "--exit-code", "HEAD", "--", *paths],
        text=True,
        capture_output=True,
        check=False,
    )
    if diff.returncode != 0:
        fail("lidar fusion sample sources were rewritten:\n" + diff.stdout[-2000:])
    app = repo / APP_REL
    for name in STOCK:
        if not (app / name).is_file():
            fail(f"missing stock file {app / name}")


def pkg(args: list[str]) -> list[str]:
    out = subprocess.run(["pkg-config", *args], text=True, capture_output=True, check=False)
    if out.returncode != 0:
        fail(f"pkg-config {' '.join(args)} failed:\n{out.stderr[-1500:]}")
    return shlex.split(out.stdout)


def compile_app(repo: Path, build: Path, dest: Path) -> Path:
    app = repo / APP_REL
    cflags = pkg(
        ["--cflags", "gstreamer-1.0", "gstreamer-app-1.0", "gstreamer-video-1.0", "yaml-cpp"]
    )
    libs = pkg(["--libs", "gstreamer-1.0", "gstreamer-app-1.0", "gstreamer-video-1.0", "yaml-cpp"])
    includes = [
        f"-I{repo / 'includes'}",
        f"-I{repo / 'src' / 'libs'}",
        f"-I{repo / 'src' / 'libs' / 'gstelements' / 'ds3d'}",
    ]
    objs: list[Path] = []
    for name in SOURCES:
        obj = dest / (Path(name).stem + ".o")
        cmd = [
            "g++",
            "-std=c++17",
            "-fPIC",
            *includes,
            *cflags,
            "-c",
            str(app / name),
            "-o",
            str(obj),
        ]
        built = subprocess.run(cmd, text=True, capture_output=True, check=False)
        if built.returncode != 0:
            fail(f"compile {name} failed:\n{built.stderr[-4000:]}")
        objs.append(obj)
    archives = [
        build / "libs/gstelements/ds3d/libgstelements_ds3d.a",
        build / "libs/nvdsgst_meta/libnvdsgst_meta.a",
        build / "libs/nvds_meta/libnvds_meta.a",
    ]
    missing = [str(path) for path in archives if not path.is_file()]
    if missing:
        fail("packet build is missing static libs:\n" + "\n".join(missing))
    binary = dest / "deepstream-3d-lidar-sensor-fusion"
    lib_dir = build / "lib"
    cmd = [
        "g++",
        "-o",
        str(binary),
        *[str(obj) for obj in objs],
        "-Wl,--export-dynamic",
        "-Wl,--disable-new-dtags",
        f"-Wl,-rpath,{lib_dir}",
        *[str(path) for path in archives],
        *libs,
        "-ldl",
        "-pthread",
        "-L/opt/rocm/lib",
        "-lamdhip64",
        *ARCHIVE_LDFLAGS,
    ]
    linked = subprocess.run(cmd, text=True, capture_output=True, check=False)
    if linked.returncode != 0:
        fail(f"link failed:\n{linked.stderr[-4000:]}")
    return binary


def run_app(binary: Path, repo: Path, build: Path) -> tuple[int, str]:
    app_dir = repo / APP_REL
    env = os.environ.copy()
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_VA_RENDER_DEVICE"] = "128"
    env["GST_PLUGIN_PATH"] = str(build / "gst-plugins")
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    lib_dir = str(build / "lib")
    prior = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = lib_dir + (":" + prior if prior else "") + ":/opt/rocm/lib"
    proc = subprocess.Popen(
        [str(binary), "-c", CONFIG],
        cwd=app_dir,
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        start_new_session=True,
    )
    assert proc.stdout is not None

    def drain(until: float, stop_on_play: bool) -> bool:
        played = False
        while time.monotonic() < until:
            ready, _, _ = select.select([proc.stdout], [], [], 0.2)
            if not ready:
                if proc.poll() is not None:
                    rest = proc.stdout.read()
                    if rest:
                        chunks.append(rest)
                    break
                continue
            line = proc.stdout.readline()
            if not line:
                break
            chunks.append(line)
            if stop_on_play and "Play..." in line:
                played = True
                break
        return played

    chunks: list[str] = []

    def reap_output() -> None:
        rest = proc.stdout.read()
        if rest:
            chunks.append(rest)

    played = drain(time.monotonic() + 120, True)
    if played and proc.poll() is None:
        drain(time.monotonic() + 20, False)
        if proc.poll() is None:
            os.killpg(proc.pid, signal.SIGINT)
            try:
                proc.wait(timeout=15)
            except subprocess.TimeoutExpired:
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait(timeout=5)
        reap_output()
    elif proc.poll() is None:
        try:
            proc.wait(timeout=2)
        except subprocess.TimeoutExpired:
            os.killpg(proc.pid, signal.SIGKILL)
            proc.wait(timeout=5)
            chunks.append("\nFAIL: app timed out before Play...\n")
        reap_output()
    else:
        reap_output()
    return proc.returncode if proc.returncode is not None else -1, "".join(chunks)


def missing_custom_libs(repo: Path, build: Path) -> list[str]:
    """Stock yaml custom libs that this build cannot dlopen.

    Filter, bridge, and mixer creation only stores config-content, so the
    process aborts on the first render dlopen and does not print the earlier
    names. Those libraries are still required by the stock config.
    """
    text = (repo / APP_REL / CONFIG).read_text(encoding="utf-8")
    search = [build / "lib", Path("/opt/rocm/lib")]
    missing: list[str] = []
    seen: set[str] = set()
    for raw in CUSTOM_LIB.findall(text):
        name = raw.strip("'\"")
        if name in seen:
            continue
        seen.add(name)
        path = Path(name)
        found = (
            path.is_file()
            if path.is_absolute()
            else any((directory / name).is_file() for directory in search)
        )
        if not found:
            missing.append(name)
    return missing


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    args = parser.parse_args()
    repo = args.repo.resolve()
    build = args.build.resolve()
    assert_render_node()
    assert_stock(repo)
    with tempfile.TemporaryDirectory(prefix="lidar-fusion-") as tmp:
        binary = compile_app(repo, build, Path(tmp))
        code, output = run_app(binary, repo, build)
    sys.stdout.write(output)
    if output and not output.endswith("\n"):
        sys.stdout.write("\n")
    print(f"{MARKER} app_exit={code}", flush=True)
    missing = missing_custom_libs(repo, build)
    for name in missing:
        print(f"MISSING_DS3D_LIB {name}", flush=True)
    if code == 77 or output.lstrip().startswith("SKIP"):
        fail("skip or exit 77 is not a lidar fusion run")
    hip_lines = [line for line in output.splitlines() if "MAINSTREAM_HIP" in line]
    for line in hip_lines:
        if HIP_LINE not in line:
            fail(f"app did not use the RX 7900 XT: {line}")
    ran = (
        code == 0
        and "Play..." in output
        and "Failed to setup" not in output
        and "open custome-lib" not in output
        and not missing
    )
    if not ran:
        detail = "\n".join(f"MISSING_DS3D_LIB {name}" for name in missing)
        fail("sensor fusion app did not run" + (f"\n{detail}" if detail else ""))
    if not any(HIP_LINE in line for line in hip_lines):
        fail("run did not print the RX 7900 XT HIP line")
    print(f"{MARKER} pass")


if __name__ == "__main__":
    main()
