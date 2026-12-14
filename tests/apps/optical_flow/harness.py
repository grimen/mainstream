#!/usr/bin/env python3
"""Unmodified deepstream-nvof-test on the discrete AMD GPU."""

import argparse
import hashlib
import json
import os
import subprocess
import sys
import tempfile
from pathlib import Path

from test_contract import assert_run

HERE = Path(__file__).resolve().parent
# Link flags the build's static archives need outside CMake (--coverage in a
# coverage build, so __gcov_init resolves). Set by CTest.
ARCHIVE_LDFLAGS = os.environ.get("MAINSTREAM_ARCHIVE_LDFLAGS", "").split()
ROOT = HERE.parents[2]
APP_C = ROOT / "src/apps/sample_apps/deepstream-nvof-test/deepstream_nvof_test.c"
FIXTURE = ROOT / "tests/fixtures/optical_flow"
MANIFEST = json.loads((FIXTURE / "manifest.json").read_text())
MEDIA_SHA256 = MANIFEST["fixture"]["sha256"]


def run(command, **kwargs):
    result = subprocess.run(command, text=True, **kwargs)
    if result.returncode != 0:
        raise RuntimeError(f"command failed ({result.returncode}): {' '.join(map(str, command))}")
    return result


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def libraries(build: Path) -> list[Path]:
    names = ("nvdsgst_meta", "nvds_meta", "nvbufsurface", "gst_helper")
    found = []
    for name in names:
        matches = list(build.rglob(f"lib{name}.a"))
        if len(matches) != 1:
            raise RuntimeError(f"required {name} library missing or ambiguous in {build}")
        found.append(matches[0])
    return found


def compile_app(build: Path, work: Path) -> tuple[Path, Path]:
    if not Path("/opt/rocm/include/hip/hip_runtime_api.h").is_file():
        raise RuntimeError("HIP headers are required")
    libs = libraries(build)
    packages = ["gstreamer-1.0", "gstreamer-video-1.0"]
    cflags = subprocess.check_output(["pkg-config", "--cflags", *packages], text=True).split()
    gst_libs = subprocess.check_output(["pkg-config", "--libs", *packages], text=True).split()
    guard = work / "cuda_hip_guard.o"
    run(["cc", "-O2", "-c", "-I/opt/rocm/include", str(HERE / "cuda_hip_guard.c"), "-o", str(guard)])
    probe = work / "liboptical_flow_flow_probe.so"
    run(
        [
            "cc",
            "-O2",
            "-shared",
            "-fPIC",
            f"-I{ROOT / 'includes'}",
            *cflags,
            str(HERE / "flow_probe.c"),
            *gst_libs,
            "-ldl",
            "-lm",
            *ARCHIVE_LDFLAGS,
            "-o",
            str(probe),
        ]
    )
    app = work / "deepstream-nvof-test"
    run(
        [
            "cc",
            "-O2",
            f"-I{HERE}",
            f"-I{ROOT / 'includes'}",
            *cflags,
            str(APP_C),
            str(guard),
            "-Wl,--start-group",
            *map(str, libs),
            "-Wl,--end-group",
            *gst_libs,
            "-L/opt/rocm/lib",
            "-lamdhip64",
            "-ldl",
            "-lm",
            *ARCHIVE_LDFLAGS,
            "-o",
            str(app),
        ]
    )
    return app, probe


def gpu_accept(build: Path) -> None:
    if os.environ.get("OPTICAL_FLOW_ALLOW_GPU") != "1":
        raise RuntimeError("OPTICAL_FLOW_ALLOW_GPU=1 is required")
    plugins = build / "gst-plugins"
    plugin = plugins / "gstnvof.so"
    if not plugin.is_file():
        raise RuntimeError("gstnvof.so is not built")
    media = FIXTURE / MANIFEST["fixture"]["path"]
    digest = sha256(media)
    if digest != MEDIA_SHA256:
        raise RuntimeError(f"MEDIA_HASH {digest} != {MEDIA_SHA256}")
    print(f"OPTICAL_FLOW_MEDIA {media.name} sha256={digest}", flush=True)
    with tempfile.TemporaryDirectory(prefix="optical-flow-") as temp_name:
        work = Path(temp_name)
        app, probe = compile_app(build, work)
        env = os.environ.copy()
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["GST_PLUGIN_PATH"] = str(plugins)
        env["LD_PRELOAD"] = str(probe)
        env["OPTICAL_FLOW_NVOF_PLUGIN"] = str(plugin)
        env.pop("MAINSTREAM_CPU_NVMM_ALIAS", None)
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        proc = subprocess.run(
            [str(app), media.resolve().as_uri()],
            cwd=work,
            env=env,
            text=True,
            capture_output=True,
            timeout=300,
        )
        text = proc.stdout + proc.stderr
        sys.stdout.write(text)
        if proc.returncode != 0:
            raise RuntimeError(f"exit {proc.returncode}")
        if "OPTICAL_FLOW_DEVICE: name=" not in text or "integrated=0" not in text or "7900" not in text:
            raise RuntimeError("discrete RX 7900 XT was not reported")
        assert_run(text)
    print("AMD_OK issue=454")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("mode", choices=("gpu-accept",))
    parser.add_argument("--build", type=Path, required=True)
    args = parser.parse_args()
    gpu_accept(args.build)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"OPTICAL_FLOW_FAIL: {exc}", file=sys.stderr)
        raise
