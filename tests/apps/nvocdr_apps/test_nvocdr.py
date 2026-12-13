#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Both unmodified nvOCDR apps run on an open libnvocdr_impl.so.

The clip paints MA1N. The library must read those pixels. A missing .so is a
failure, not a skip.
"""

from __future__ import annotations

import argparse
import os
import subprocess
import sys
import tempfile
from pathlib import Path

MARKER = "NVOCDR_APPS_NVOCDR"
WORD = "MA1N"
WIDTH = 1280
HEIGHT = 720
CELL = 48
FRAMES = 8
HIP_LINE = (
    "MAINSTREAM_HIP name=AMD Radeon RX 7900 XT arch=gfx1100 "
    "pciDeviceID=0x744c integrated=0 device=0"
)
# 5x7, bit 4 is the left column. The app does not contain this table.
GLYPHS = {
    "M": (0b10001, 0b11011, 0b10101, 0b10101, 0b10001, 0b10001, 0b10001),
    "A": (0b01110, 0b10001, 0b10001, 0b11111, 0b10001, 0b10001, 0b10001),
    "1": (0b00100, 0b01100, 0b00100, 0b00100, 0b00100, 0b00100, 0b01110),
    "N": (0b10001, 0b11001, 0b10101, 0b10011, 0b10001, 0b10001, 0b10001),
}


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


def paint_clip(path: Path) -> None:
    stride = WIDTH
    y_size = stride * HEIGHT
    frame = bytearray([235]) * y_size + bytearray([128]) * (stride * HEIGHT // 2)
    x = 64
    y0 = 64
    for char in WORD:
        rows = GLYPHS[char]
        for row, bits in enumerate(rows):
            for col in range(5):
                if ((bits >> (4 - col)) & 1) == 0:
                    continue
                left = x + col * CELL
                top = y0 + row * CELL
                for py in range(top, top + CELL):
                    start = py * stride + left
                    frame[start : start + CELL] = b"\x10" * CELL
        x += 6 * CELL
    blob = bytes(frame) * FRAMES
    path.write_bytes(blob)


def encode_clip(raw: Path, mp4: Path, env: dict[str, str]) -> None:
    parser = "rawvideoparse"
    probe = subprocess.run(
        ["gst-inspect-1.0", parser],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    if probe.returncode != 0:
        parser = "videoparse"
    cmd = [
        "gst-launch-1.0",
        "-e",
        "filesrc",
        f"location={raw}",
        "!",
        parser,
        f"width={WIDTH}",
        f"height={HEIGHT}",
        "format=nv12",
        "framerate=30/1",
        "!",
        "vah264enc",
        "bitrate=20000",
        "!",
        "h264parse",
        "!",
        "mp4mux",
        "!",
        "filesink",
        f"location={mp4}",
    ]
    result = subprocess.run(
        cmd, env=env, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False
    )
    if result.returncode != 0 or not mp4.is_file() or mp4.stat().st_size < 64:
        fail(f"clip encode failed ({result.returncode}):\n{result.stdout[-2000:]}")
    if "vah264enc" not in result.stdout and "vah264enc" not in " ".join(cmd):
        fail("clip encode did not use vah264enc")


def stage_yaml(stock: Path, dest: Path, clip: Path, lib: Path, dictionary: Path, filename: str) -> None:
    text = stock.read_text()
    text = text.replace(
        "file:///workspace/nvocdr/pexels-george-morina-5266796.mp4",
        clip.as_uri(),
    )
    text = text.replace(
        "/opt/nvidia/deepstream/deepstream/lib/libnvocdr_impl.so",
        str(lib),
    )
    text = text.replace(
        "ocrnet-dict-path:../../../models/nvocdr/character_list",
        f"ocrnet-dict-path:{dictionary}",
    )
    text = text.replace("filename: test", f"filename: {filename}")
    if "libnvocdr_impl.so" not in text:
        fail("staged config lost libnvocdr_impl.so")
    if "/opt/nvidia/deepstream" in text and "libnvocdr_impl.so" in text.split("/opt/nvidia/deepstream", 1)[-1][:80]:
        fail("staged config still points customlib-name at /opt/nvidia")
    dest.write_text(text)


def child_env(repo: Path, build: Path) -> dict[str, str]:
    env = os.environ.copy()
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_VA_RENDER_DEVICE"] = "128"
    env["GST_PLUGIN_PATH"] = str(build / "gst-plugins")
    env["GST_DEBUG"] = "nvv4l2decoder:4,GST_ELEMENT_FACTORY:4"
    env["PYTHONUNBUFFERED"] = "1"
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    for key in (
        "MAINSTREAM_PYDS_VA_HOOK",
        "MAINSTREAM_PYDS_ACCEPT_VA_CAPS",
        "MAINSTREAM_PYDS_BOOTSTRAP_HOOK",
        "MAINSTREAM_CPU_NVMM_ALIAS",
        "GST_PLUGIN_FEATURE_RANK",
    ):
        env.pop(key, None)
    prior = env.get("PYTHONPATH", "")
    # The build directory may sit anywhere (build/host), so take the
    # bindings from the checkout, not from the build's parent.
    repo_bindings = repo / "src/bindings"
    env["PYTHONPATH"] = str(repo_bindings) + (os.pathsep + prior if prior else "")
    return env


def run(argv: list[str], cwd: Path, env: dict[str, str], timeout: int) -> tuple[int, str]:
    joined = " ".join(argv)
    for banned in ("cuda_runtime_stub", "amd_cuda", "bootstrap", "libnvinfer"):
        if banned in joined:
            fail(f"{banned} is on the launch line: {argv}")
    try:
        result = subprocess.run(
            argv,
            cwd=cwd,
            env=env,
            text=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            timeout=timeout,
            check=False,
        )
    except subprocess.TimeoutExpired as exc:
        # The stock app stays in its main loop when the custom lib fails to
        # open: GStreamer aborts the state change and does not post a bus error.
        out = exc.stdout or ""
        if isinstance(out, bytes):
            out = out.decode("utf-8", "replace")
        return 124, out + "\nTIMEOUT\n"
    return result.returncode, result.stdout


def check_common(name: str, output: str) -> None:
    if "avdec_h264" in output:
        fail(f"{name} decoded with avdec_h264:\n{output[-2500:]}")
    if 'creating element "vah264dec"' not in output and "vah264dec" not in output:
        fail(f"{name} did not use vah264dec:\n{output[-2500:]}")
    if "libnvinfer" in output or "TensorRT" in output:
        fail(f"{name} referenced TensorRT:\n{output[-1500:]}")
    if "NVOCDR open-backend" not in output:
        fail(f"{name} did not load the open backend:\n{output[-2500:]}")
    if f"NVOCDR text={WORD}" not in output:
        fail(f"{name} did not read {WORD} from the frame:\n{output[-2500:]}")
    if "Traceback" in output:
        fail(f"{name} raised:\n{output[-2500:]}")


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--app", type=Path, required=True)
    parser.add_argument("--lib", type=Path, required=True)
    args = parser.parse_args()
    repo = args.repo.resolve()
    build = args.build.resolve()
    app = args.app.resolve()
    lib = args.lib.resolve()
    assert_render_node()
    if not app.is_file():
        fail(f"nvOCDR app binary missing: {app}")
    stock = repo / "src/apps/tao_apps/configs/app/nvocdr_app_config.yml"
    py_app = (
        repo / "src/apps/tao_apps/pysm-apps/tao_others/deepstream-nvocdr-app/deepstream_nvocdr_app.py"
    )
    launcher = repo / "tests/apps/tao_app_suite/py_launch.py"
    if not stock.is_file() or not py_app.is_file() or not launcher.is_file():
        fail("nvOCDR sources or launcher missing")

    env = child_env(repo, build)
    with tempfile.TemporaryDirectory(prefix="nvocdr-apps-") as raw_dir:
        work = Path(raw_dir)
        raw = work / "clip.nv12"
        mp4 = work / "clip.mp4"
        paint_clip(raw)
        encode_clip(raw, mp4, env)
        dictionary = work / "character_list"
        dictionary.write_text("".join(f"{c}\n" for c in "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ"))
        cpp_dir = work / "cpp"
        py_dir = work / "py"
        cpp_dir.mkdir()
        py_dir.mkdir()
        cpp_yaml = cpp_dir / "nvocdr_app_config.yml"
        py_yaml = py_dir / "nvocdr_app_config.yml"
        stage_yaml(stock, cpp_yaml, mp4, lib, dictionary, "nvocdr-cpp")
        stage_yaml(stock, py_yaml, mp4, lib, dictionary, "nvocdr-py")

        print("launch c++", flush=True)
        cpp_code, cpp_out = run([str(app), str(cpp_yaml)], cpp_dir, env, 180)
        print(f"c++ exit {cpp_code}", flush=True)
        print("launch python", flush=True)
        py_code, py_out = run(
            [
                sys.executable,
                str(launcher),
                "--app-dir",
                str(py_app.parent),
                "--child-chdir",
                str(py_dir),
                "--",
                str(py_app),
                str(py_yaml),
            ],
            py_dir,
            env,
            180,
        )
        print("--- c++ ---")
        print(cpp_out[-6000:])
        print("--- python ---")
        print(py_out[-6000:])
        if cpp_code != 0:
            fail(f"c++ nvOCDR exit {cpp_code}")
        if py_code != 0:
            fail(f"python nvOCDR exit {py_code}")
        check_common("c++", cpp_out)
        check_common("python", py_out)
        if HIP_LINE not in cpp_out:
            fail(f"c++ did not query the RX 7900 XT:\n{cpp_out[-2000:]}")
        if "End of stream" not in cpp_out:
            fail(f"c++ did not reach EOS:\n{cpp_out[-2000:]}")
        if "###Decodebin pick nvidia decoder plugin." not in cpp_out:
            fail(f"c++ decodebin did not pick the NVIDIA decoder:\n{cpp_out[-2000:]}")
        cpp_mp4 = cpp_dir / "nvocdr-cpp.mp4"
        py_mp4 = py_dir / "nvocdr-py.mp4"
        if not cpp_mp4.is_file() or cpp_mp4.stat().st_size < 64:
            fail("c++ did not write the encoded file")
        if not py_mp4.is_file() or py_mp4.stat().st_size < 64:
            fail("python did not write the encoded file")
    print(MARKER)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
