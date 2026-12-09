#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""test1–test4 and the other pristine app hosts link and reach EOS.

The stock link is Mainstream headers plus Mainstream libraries. A per-test
cuda_runtime_stub.c or NvInfer.h is a failure, not a skip. Decode of the
file apps runs on the RX 7900 XT (renderD128, PCI 0x744c).
HIP_VISIBLE_DEVICES=0 is set only on the app child.
"""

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

ROOT = Path(__file__).resolve().parents[3]
EOS_MARK = "End of stream"
HIP_RE = re.compile(
    r"STOCK_APP_LINK_HIP name=(.*) arch=(\S+) pciDeviceID=(0x[0-9a-fA-F]+) "
    r"integrated=(\d+) device=(\d+)"
)
DECODER_RE = re.compile(r"selected decoder backend (\S+)")

AUDITED = (
    "tests/libs/gstelements/eglsink/CMakeLists.txt",
    "tests/libs/obj_encode/CMakeLists.txt",
    "tests/apps/test2_e2e/CMakeLists.txt",
    "tests/apps/test3_multiuri/CMakeLists.txt",
    "tests/apps/pipeline_live/CMakeLists.txt",
    "tests/apps/user_metadata/CMakeLists.txt",
    "tests/apps/ucx_sample/CMakeLists.txt",
    "tests/apps/gst_metadata/CMakeLists.txt",
    "tests/apps/nvdsanalytics_host/CMakeLists.txt",
    "tests/apps/deepstream_testsr/CMakeLists.txt",
    "tests/apps/deepstream_server/CMakeLists.txt",
    "tests/apps/deepstream_server/run_makefile_host.sh",
    "tests/apps/runtime_source_add_delete/CMakeLists.txt",
    "tests/apps/runtime_source_add_delete/run_deepstream_rt_source_host.sh",
    "tests/apps/deepstream_nmos/CMakeLists.txt",
    "tests/apps/appsrc_test/run_deepstream_appsrc_test_host.sh",
    "tests/apps/demuxer_static/run_host.sh",
    "tests/apps/demuxer_dynamic/run_host.sh",
)
STRICT_TEST1_TO_4 = (
    "tests/libs/gstelements/eglsink/CMakeLists.txt",
    "tests/apps/test2_e2e/CMakeLists.txt",
    "tests/apps/test2_e2e/run_deepstream_test2_host.sh",
    "tests/apps/test3_multiuri/CMakeLists.txt",
    "tests/apps/test3_multiuri/run_deepstream_test3_host.sh",
    "tests/apps/pipeline_live/CMakeLists.txt",
    "tests/apps/pipeline_live/run_deepstream_test4_host.sh",
)
FORBIDDEN_STRICT = ("stub", "standin", "stand-in", "shim", "LD_PRELOAD")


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


def audit_sources() -> None:
    manifest = json.loads((Path(__file__).with_name("stock_sources.json")).read_text())
    if manifest["nvidia_revision"] != "0e05420b3d0e90471b70ac544c8e275f390eccec":
        fail("stock-source manifest is not pinned to the NVIDIA 9.1 import")
    for relative, expected in manifest["sha256"].items():
        path = ROOT / relative
        if not path.is_file():
            fail(f"missing pristine source {relative}")
        actual = hashlib.sha256(path.read_bytes()).hexdigest()
        if actual != expected:
            fail(f"{relative}: SHA256 {actual}, want NVIDIA source {expected}")
    print(f"SOURCE_AUDIT {len(manifest['sha256'])} NVIDIA source files match", flush=True)


def audit_link_lines() -> None:
    offenders: list[str] = []
    for relative in AUDITED:
        path = ROOT / relative
        if not path.is_file():
            fail(f"missing build file {relative}")
        text = path.read_text()
        if "cuda_runtime_stub.c" in text:
            offenders.append(f"{relative}: cuda_runtime_stub.c")
        if "NvInfer.h" in text:
            offenders.append(f"{relative}: NvInfer.h stand-in")
    for relative in STRICT_TEST1_TO_4:
        text = (ROOT / relative).read_text()
        for token in FORBIDDEN_STRICT:
            if token in text:
                offenders.append(f"{relative}: forbidden strict-lane token {token}")
    if offenders:
        for line in offenders:
            print(f"STANDIN {line}", flush=True)
        fail("stock test1–test4 still use per-test compatibility components")
    print("LINK_AUDIT test1–test4 use only production compatibility components", flush=True)


def child_env(build: Path) -> dict[str, str]:
    env = os.environ.copy()
    env.pop("HIP_VISIBLE_DEVICES", None)
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["MAINSTREAM_VA_RENDER_DEVICE"] = "128"
    env["GST_PLUGIN_PATH"] = str(build / "gst-plugins")
    env["GST_REGISTRY"] = str(build / "gst-registry-758.bin")
    env["GST_DEBUG"] = "nvv4l2decoder:4"
    env["GST_DEBUG_NO_COLOR"] = "1"
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    return env


def require_7900(label: str, output: str) -> None:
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


def write_clip(path: Path) -> None:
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
        "video/x-h264,stream-format=byte-stream",
        "!",
        "filesink",
        f"location={path}",
    ]
    result = run(command, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    if result.returncode != 0 or not path.is_file() or path.stat().st_size == 0:
        fail(f"could not write the finite clip: {result.stdout}")


def executable(build: Path, *parts: str) -> Path:
    path = build.joinpath(*parts)
    if not path.is_file() or not os.access(path, os.X_OK):
        fail(f"missing binary {path}")
    return path


def run_test1(build: Path) -> None:
    binary = executable(
        build, "tests", "libs", "gstelements", "eglsink", "deepstream_test1_host"
    )
    src = ROOT / "tests" / "apps" / "sample_test1"
    with tempfile.TemporaryDirectory(prefix="stock_app_link-test1-") as tmp:
        work = Path(tmp)
        write_clip(work / "stream.h264")
        (work / "dstest1_pgie_config.txt").write_text(
            (src / "dstest1_pgie_config.txt").read_text()
        )
        labels = src / "labels.txt"
        if labels.is_file():
            (work / "labels.txt").write_text(labels.read_text())
        result = run(
            [str(binary), "stream.h264"],
            cwd=work,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            env=child_env(build),
            stdin=subprocess.DEVNULL,
            timeout=90,
        )
    sys.stdout.write(result.stdout)
    if result.returncode != 0:
        fail(f"deepstream-test1 exited {result.returncode}")
    if EOS_MARK not in result.stdout:
        fail("deepstream-test1 did not reach EOS")
    if "ERROR from element" in result.stdout or "could not be created" in result.stdout:
        fail("deepstream-test1 pipeline failed")
    require_7900("deepstream-test1", result.stdout)
    print("deepstream-test1 EOS on the 7900 XT", flush=True)


def run_wrapper(
    label: str, command: list[str], build: Path, timeout: int, require_hip: bool
) -> None:
    result = run(
        command,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        env=child_env(build),
        stdin=subprocess.DEVNULL,
        timeout=timeout,
    )
    sys.stdout.write(result.stdout)
    if result.returncode != 0:
        fail(f"{label} exited {result.returncode}")
    if EOS_MARK not in result.stdout:
        fail(f"{label} did not reach EOS")
    if require_hip:
        require_7900(label, result.stdout)
    else:
        decoders = DECODER_RE.findall(result.stdout)
        print(f"{label} decoders={decoders}", flush=True)
        if not decoders:
            fail(f"{label} did not select a decoder")
        if any(not (name == "vah264dec" or name.startswith("varenderD128")) for name in decoders):
            fail(f"{label} decoder was not the 7900 XT VA backend: {decoders}")
    print(f"{label} EOS on the 7900 XT", flush=True)


def run_test2(build: Path) -> None:
    run_wrapper(
        "deepstream-test2",
        [
            "/bin/sh",
            str(ROOT / "tests/apps/test2_e2e/run_deepstream_test2_host.sh"),
            "dummy",
            str(executable(build, "tests", "apps", "test2_e2e", "deepstream_test2_host")),
            str(build / "gst-plugins"),
            str(ROOT / "tests/apps/test2_e2e/host"),
            str(ROOT / "src/apps/sample_apps/deepstream-test2"),
            str(ROOT),
        ],
        build,
        90,
        True,
    )


def run_test3(build: Path) -> None:
    run_wrapper(
        "deepstream-test3",
        [
            "/bin/sh",
            str(ROOT / "tests/apps/test3_multiuri/run_deepstream_test3_host.sh"),
            "uri",
            str(executable(build, "tests", "apps", "test3_multiuri", "deepstream_test3_host")),
            str(build / "gst-plugins"),
            str(executable(build, "tests", "apps", "test3_multiuri", "libtest3_fixed_bbox_parser.so")),
            str(ROOT / "src/apps/sample_apps/deepstream-test3"),
        ],
        build,
        90,
        False,
    )


def run_test4(build: Path) -> None:
    run_wrapper(
        "deepstream-test4",
        [
            "/bin/sh",
            str(ROOT / "tests/apps/pipeline_live/run_deepstream_test4_host.sh"),
            str(executable(build, "tests", "apps", "pipeline_live", "deepstream_test4_host")),
            str(build / "gst-plugins"),
            str(executable(build, "tests", "apps", "pipeline_live", "libtest4_fixed_bbox_parser.so")),
        ],
        build,
        90,
        True,
    )


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--audit-only", action="store_true")
    args = parser.parse_args()
    build = args.build.resolve()
    audit_sources()
    audit_link_lines()
    if args.audit_only:
        print("STOCK_CONTRACT_STOCK_CONTRACT_AUDIT", flush=True)
        return
    assert_host_gpu()
    run_test1(build)
    run_test2(build)
    run_test3(build)
    run_test4(build)
    print("STOCK_APP_LINK_STOCK_LINK_EOS", flush=True)


if __name__ == "__main__":
    try:
        main()
    except subprocess.TimeoutExpired as exc:
        fail(f"app timed out: {exc.cmd}")
