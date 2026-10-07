#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Issue #767. The unmodified CuPy multistream sample runs on the RX 7900 XT.

The stock script is launched from its own directory so its nvinfer config is
the one NVIDIA shipped. HIP_VISIBLE_DEVICES and MAINSTREAM_VA_RENDER_DEVICE
are set only on the app (and the clip encoder) child.
"""

from __future__ import annotations

import argparse
import os
import re
import select
import subprocess
import sys
import tempfile
import time
from pathlib import Path

MARKER = "ISSUE_767_CUPY"
PIN = "8ad0349ed7a496fae35ebb21c350641727070b89"
HIP_LINE = (
    "MAINSTREAM_HIP name=AMD Radeon RX 7900 XT arch=gfx1100 "
    "pciDeviceID=0x744c integrated=0 device=0"
)
CLIP_BUFFERS = 8
APP_REL = (
    "apps/deepstream-imagedata-multistream-cupy/"
    "deepstream_imagedata-multistream_cupy.py"
)
# The probe prints Frame Number only after this in-place CuPy write.
CUPY_WRITE = "n_frame_gpu[:, :, 0] = 0.5 * n_frame_gpu[:, :, 0] + 0.5"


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
    if vendor != 0x1002 or pci != 0x744c:
        fail(f"renderD128 is {vendor:#x}:{pci:#x}, want 1002:744c")


def pin_ok(root: Path) -> bool:
    head = subprocess.run(
        ["git", "-C", str(root), "rev-parse", "HEAD"],
        text=True,
        capture_output=True,
        check=False,
    )
    return head.returncode == 0 and head.stdout.strip() == PIN


def ensure_apps(dest: Path) -> Path:
    script = dest / APP_REL
    if script.is_file():
        if not pin_ok(dest):
            fail(f"python apps checkout is not {PIN}: {dest}")
        return dest
    if dest.exists():
        fail(f"pinned deepstream_python_apps checkout missing: {script}")
    dest.parent.mkdir(parents=True, exist_ok=True)
    cmd = ["git", "clone", "--filter=blob:none"]
    reference = Path("/home/jonas/Dev/deepstream_python_apps-8ad0349")
    if pin_ok(reference):
        cmd.extend(["--reference", str(reference)])
    cmd.extend(
        [
            "https://github.com/NVIDIA-AI-IOT/deepstream_python_apps.git",
            str(dest),
        ]
    )
    cloned = subprocess.run(cmd, text=True, capture_output=True, check=False)
    if cloned.returncode:
        fail(f"clone of deepstream_python_apps failed:\n{cloned.stderr[-1500:]}")
    checked = subprocess.run(
        ["git", "-C", str(dest), "checkout", PIN],
        text=True,
        capture_output=True,
        check=False,
    )
    if checked.returncode or not script.is_file() or not pin_ok(dest):
        fail(f"checkout {PIN} failed:\n{checked.stderr[-1500:]}")
    return dest


def assert_stock_script(script: Path) -> str:
    text = script.read_text(encoding="utf-8")
    required = (
        "import cupy as cp",
        "cp.cuda.UnownedMemory",
        "cp.cuda.MemoryPointer",
        "cp.ndarray",
        "pyds.get_nvds_buf_surface_gpu",
        CUPY_WRITE,
        'config-file-path', "dstest_imagedata_cupy_config.txt",
    )
    for needle in required:
        if needle not in text:
            fail(f"stock CuPy script was rewritten, missing {needle!r}")
    if "import numpy" in text or re.search(r"numpy\s+as\s+cp", text):
        fail("stock CuPy script was rewritten to NumPy")
    config = script.parent / "dstest_imagedata_cupy_config.txt"
    if not config.is_file():
        fail(f"stock nvinfer config missing: {config}")
    return text


def child_env(repo: Path, build: Path, apps: Path, work: Path) -> dict[str, str]:
    env = os.environ.copy()
    for key in (
        "MAINSTREAM_PYDS_VA_HOOK",
        "MAINSTREAM_PYDS_ACCEPT_VA_CAPS",
        "MAINSTREAM_PYDS_BOOTSTRAP_HOOK",
        "MAINSTREAM_CPU_NVMM_ALIAS",
        "DISPLAY",
        "WAYLAND_DISPLAY",
        "HIP_VISIBLE_DEVICES",
        "MAINSTREAM_VA_RENDER_DEVICE",
    ):
        env.pop(key, None)
    env["PYTHONDONTWRITEBYTECODE"] = "1"
    env["PYTHONUNBUFFERED"] = "1"
    env["PYTHONPATH"] = os.pathsep.join(
        (str(work), str(repo / "src/bindings"), str(apps))
    )
    env["GST_PLUGIN_PATH"] = os.pathsep.join(
        [str(build / "gst-plugins"), env.get("GST_PLUGIN_PATH", "")]
    )
    env["GST_REGISTRY"] = str(work / "registry.bin")
    env["GST_DEBUG_NO_COLOR"] = "1"
    env["GST_DEBUG"] = "nvv4l2decoder:4,GST_ELEMENT_FACTORY:4"
    # The 7900 XT is ordinal 0 / renderD128. The 780M stays visible to the suite.
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_VA_RENDER_DEVICE"] = "128"
    env.pop("GST_PLUGIN_FEATURE_RANK", None)
    return env


def reject_hooks(argv: list[str], env: dict[str, str]) -> None:
    joined = " ".join(argv)
    if "bootstrap" in joined or "amd_cuda" in joined or "cuda_runtime_stub" in joined:
        fail(f"launch is not the stock script: {argv}")
    if env.get("MAINSTREAM_PYDS_VA_HOOK") or env.get("MAINSTREAM_PYDS_BOOTSTRAP_HOOK"):
        fail("launch enables a caps hook or bootstrap hook")
    if "numpy" in Path(argv[1]).name:
        fail(f"launch is a NumPy rewrite: {argv}")


def run(argv: list[str], cwd: Path, env: dict[str, str], timeout: int) -> str:
    reject_hooks(argv, env)
    proc = subprocess.Popen(
        argv,
        cwd=cwd,
        env=env,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        bufsize=1,
    )
    assert proc.stdout is not None
    chunks: list[str] = []
    deadline = time.monotonic() + timeout
    timed_out = False
    try:
        while time.monotonic() < deadline:
            if proc.poll() is not None:
                chunks.append(proc.stdout.read())
                break
            ready, _, _ = select.select([proc.stdout], [], [], 0.2)
            if not ready:
                continue
            line = proc.stdout.readline()
            if line == "":
                break
            chunks.append(line)
        else:
            timed_out = True
            proc.terminate()
        if proc.poll() is None:
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
                proc.wait(timeout=5)
        else:
            proc.wait(timeout=5)
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
    output = "".join(chunks)
    if proc.returncode == 77:
        fail(f"CuPy sample skipped (exit 77):\n{output[-2500:]}")
    if timed_out:
        fail(f"CuPy sample timed out after {timeout}s:\n{output[-2500:]}")
    if proc.returncode:
        fail(f"CuPy sample exit {proc.returncode}:\n{output[-4000:]}")
    return output


def generate_clip(work: Path, env: dict[str, str]) -> Path:
    path = work / "clip.mp4"
    argv = [
        "gst-launch-1.0",
        "-q",
        "videotestsrc",
        f"num-buffers={CLIP_BUFFERS}",
        "pattern=ball",
        "!",
        "video/x-raw,format=NV12,width=320,height=240,framerate=15/1",
        "!",
        "vah264enc",
        "!",
        "h264parse",
        "!",
        "mp4mux",
        "!",
        "filesink",
        f"location={path}",
    ]
    result = subprocess.run(argv, cwd=work, env=env, capture_output=True, text=True, check=False)
    if result.returncode or not path.is_file() or path.stat().st_size == 0:
        fail(
            "vah264enc clip failed "
            f"(exit {result.returncode}):\n{(result.stderr or result.stdout)[-1500:]}"
        )
    return path


def check(output: str, env: dict[str, str]) -> None:
    if "pyds_va_caps_hook" in output or "MAINSTREAM_PYDS_BOOTSTRAP_HOOK" in output:
        fail(f"output shows a caps hook or bootstrap hook:\n{output[-2000:]}")
    if "ModuleNotFoundError" in output or "Traceback" in output:
        fail(f"CuPy sample traceback:\n{output[-2500:]}")
    if "Decodebin did not pick nvidia decoder plugin" in output:
        fail(f"decodebin rejected the NVMM pad:\n{output[-2000:]}")
    if 'creating element "vah264dec"' not in output:
        fail(f"sample did not decode with vah264dec:\n{output[-2000:]}")
    if re.search(r'creating element "(?:avdec_h264|openh264dec)"', output):
        fail("sample fell back to a software H.264 decoder")
    if HIP_LINE not in output:
        fail(f"sample did not query the RX 7900 XT:\n{output[-2000:]}")
    if "End-of-stream" not in output or "Exiting app" not in output:
        fail(f"sample did not reach EOS:\n{output[-2000:]}")
    if not re.search(r"Frame Number=\s*\d+", output):
        fail(f"sample did not print a frame after the CuPy write:\n{output[-2000:]}")
    probe = subprocess.run(
        [sys.executable, "-c", "import cupy; print(cupy.__file__)"],
        env=env,
        text=True,
        capture_output=True,
        check=False,
    )
    cupy_file = (probe.stdout or probe.stderr).strip()
    if probe.returncode or "cupy" not in cupy_file:
        fail(f"import cupy failed in the app environment:\n{cupy_file}")
    print(f"cupy_file={cupy_file}")
    # Frame Number is printed only after the stock in-place write. An in-repo
    # surface must also log the write; a ROCm wheel is the real writer.
    in_repo = "/src/bindings/cupy" in cupy_file or (
        cupy_file.endswith("/cupy/__init__.py") and "site-packages" not in cupy_file
    )
    if in_repo and "CUPY_HIP_WRITE" not in output:
        fail("in-repo CuPy did not write the HIP frame")
    if "site-packages" in cupy_file and "CUPY_HIP_WRITE" in output:
        fail("a wheel path also logged the in-repo touch marker")
    for line in output.splitlines():
        if (
            "CUPY_HIP_WRITE" in line
            or "Frame Number=" in line
            or "MAINSTREAM_HIP " in line
            or 'creating element "vah264dec"' in line
            or "avdec_h264" in line
            or "End-of-stream" in line
        ):
            print(line)


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--apps")
    args = parser.parse_args()
    repo = args.repo.resolve()
    build = args.build.resolve()
    if not (build / "gst-plugins").is_dir():
        fail(f"plugins missing: {build / 'gst-plugins'}")
    assert_render_node()
    apps_root = Path(args.apps).resolve() if args.apps else build / "deepstream_python_apps"
    apps_root = ensure_apps(apps_root)
    script = apps_root / APP_REL
    assert_stock_script(script)
    with tempfile.TemporaryDirectory(prefix="issue-767-") as name:
        work = Path(name)
        env = child_env(repo, build, apps_root / "apps", work)
        clip = generate_clip(work, env)
        argv = [sys.executable, str(script), "-i", clip.as_uri()]
        print(f"launch {' '.join(argv)}", flush=True)
        # cwd is the stock app directory so dstest_imagedata_cupy_config.txt is used.
        output = run(argv, script.parent, env, 180)
        check(output, env)
    print(MARKER)
    print("unmodified deepstream-imagedata-multistream-cupy ran on the RX 7900 XT")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
