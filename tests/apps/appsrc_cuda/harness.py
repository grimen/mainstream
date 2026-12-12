#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Build and run the unmodified deepstream-appsrc-cuda-test sample.

The NVIDIA Makefile wants CUDA_VER and /opt/nvidia. This harness compiles that
same .c against the HIP shim and mainstream libraries. The nvinfer config in
the run directory is a fixture: the issue asks for a MIGraphX model, and the
shipped file still points at the NVIDIA ResNet18 paths.
"""

from __future__ import annotations

import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
# Link flags the build's static archives need outside CMake (--coverage in a
# coverage build, so __gcov_init resolves). Set by CTest.
ARCHIVE_LDFLAGS = os.environ.get("MAINSTREAM_ARCHIVE_LDFLAGS", "").split()
ROOT = HERE.parents[2]
APP_C = ROOT / "src/apps/sample_apps/deepstream-appsrc-cuda-test/deepstream_appsrc_cuda_test_app.c"
SHIPPED_CFG = ROOT / "src/apps/sample_apps/deepstream-appsrc-cuda-test/dstest_appsrc_config.txt"
WIDTH = 640
HEIGHT = 640
FPS = 30
FRAMES = 2
FRAME_RE = re.compile(
    r"Frame Number = (\d+) Number of objects = (\d+) "
    r"Vehicle Count = (\d+) Person Count = (\d+)"
)
COMPILE_RE = re.compile(r"onnx compiled backend=(\S+) target=(\S+)")


def run(command, **kwargs):
    result = subprocess.run(command, check=False, **kwargs)
    if result.returncode != 0:
        raise RuntimeError(f"command failed ({result.returncode}): {' '.join(map(str, command))}")
    return result


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    digest.update(path.read_bytes())
    return digest.hexdigest()


def find_model() -> Path:
    explicit = os.environ.get("APPSRC_CUDA_MODEL")
    if explicit:
        path = Path(explicit)
        if path.is_file():
            return path
        raise RuntimeError(f"MODEL_MISSING {path}")
    roots = []
    if os.environ.get("MAINSTREAM_MODELS_DIR"):
        roots.append(Path(os.environ["MAINSTREAM_MODELS_DIR"]))
    roots.extend(
        [
            ROOT / "tests" / "models",
            ROOT / "docs" / "research" / "inference" / "models",
            Path.home() / "Dev/mainstream-models/docs/research/inference/models",
        ]
    )
    for root in roots:
        candidate = root / "yolo11n.onnx"
        if candidate.is_file():
            return candidate
    raise RuntimeError("MODEL_MISSING yolo11n.onnx")


def find_image() -> Path:
    path = ROOT / "tests/apps/sample_test1/person_clip.jpg"
    if not path.is_file():
        raise RuntimeError(f"IMAGE_MISSING {path}")
    return path


def write_config(path: Path, model: Path) -> None:
    path.write_text(
        "\n".join(
            [
                "[property]",
                "gpu-id=0",
                "net-scale-factor=0.00392156862745098",
                "model-color-format=0",
                f"onnx-file={model}",
                "batch-size=1",
                "network-mode=0",
                "network-type=0",
                "num-detected-classes=80",
                "interval=0",
                "gie-unique-id=1",
                "infer-dims=3;640;640",
                "cluster-mode=2",
                "maintain-aspect-ratio=1",
                "symmetric-padding=1",
                "process-mode=1",
                "",
                "[class-attrs-all]",
                "pre-cluster-threshold=0.10",
                "topk=20",
                "nms-iou-threshold=0.45",
                "",
            ]
        )
    )


def libraries(build: Path) -> list[Path]:
    names = ("nvdsgst_meta", "nvds_meta", "nvbufsurface", "nvbufsurftransform")
    found = []
    for name in names:
        matches = list(build.rglob(f"lib{name}.a"))
        if len(matches) != 1:
            raise RuntimeError(f"required {name} library missing or ambiguous in {build}")
        found.append(matches[0])
    return found


def compile_app(build: Path, work: Path) -> Path:
    if not Path("/opt/rocm/include/hip/hip_runtime_api.h").is_file():
        raise RuntimeError("HIP headers are required")
    libs = libraries(build)
    cflags = subprocess.check_output(
        ["pkg-config", "--cflags", "gstreamer-1.0", "gstreamer-app-1.0"], text=True
    ).split()
    gst_libs = subprocess.check_output(
        ["pkg-config", "--libs", "gstreamer-1.0", "gstreamer-app-1.0"], text=True
    ).split()
    src = work / "deepstream_appsrc_cuda_test_app.c"
    shutil.copy2(APP_C, src)
    app = work / "deepstream-appsrc-cuda-test"
    command = [
        "cc",
        "-O2",
        f"-I{HERE}",
        f"-I{ROOT / 'includes'}",
        "-I/opt/rocm/include",
        *cflags,
        str(src),
        str(HERE / "cuda_hip_guard.c"),
        str(HERE / "event_observer.c"),
        "-Wl,--wrap=gst_element_factory_make",
        "-Wl,--start-group",
        *map(str, libs),
        "-Wl,--end-group",
        *gst_libs,
        "-L/opt/rocm/lib",
        "-lamdhip64",
        "-ldl",
        "-lpthread",
        "-lm",
        *ARCHIVE_LDFLAGS,
        "-o",
        str(app),
    ]
    run(command)
    return app


def make_raw(image: Path, fmt: str, dest: Path) -> None:
    pix = {"RGBA": "rgba", "NV12": "nv12", "I420": "yuv420p"}[fmt]
    one = dest.with_suffix(".one")
    run(
        [
            "ffmpeg",
            "-y",
            "-loglevel",
            "error",
            "-i",
            str(image),
            "-vf",
            f"scale={WIDTH}:{HEIGHT}",
            "-pix_fmt",
            pix,
            "-frames:v",
            "1",
            "-f",
            "rawvideo",
            str(one),
        ]
    )
    frame = one.read_bytes()
    one.unlink()
    expected = WIDTH * HEIGHT * (4 if fmt == "RGBA" else 3) // (1 if fmt == "RGBA" else 2)
    if len(frame) != expected:
        raise RuntimeError(f"{fmt}: raw frame is {len(frame)} bytes, expected {expected}")
    dest.write_bytes(frame * FRAMES)


def assert_output(text: str, fmt: str) -> None:
    if "ERROR from element" in text or "Elements could not be linked" in text:
        raise RuntimeError(f"{fmt}: pipeline error")
    if "dummy passthrough" in text:
        raise RuntimeError(f"{fmt}: nvinfer dummy passthrough")
    if "APPSRC_CUDA_CUDA_FAIL" in text:
        raise RuntimeError(f"{fmt}: device residency failed")
    device = re.search(r"APPSRC_CUDA_DEVICE: name=(.*) integrated=(\d+)", text)
    if not device:
        raise RuntimeError(f"{fmt}: missing device identity")
    name, integrated = device.group(1), device.group(2)
    if integrated != "0" or not any(token in name for token in ("7900", "Navi", "gfx1100")):
        raise RuntimeError(
            f"{fmt}: expected the discrete 7900 XT, got {name!r} integrated={integrated}"
        )
    if f"APPSRC_CUDA_APPSRC_NVMM format={fmt}" not in text:
        raise RuntimeError(f"{fmt}: appsrc did not negotiate memory:NVMM")
    if text.count("APPSRC_CUDA_APPSRC_DEVICE_BUFFER") < FRAMES:
        raise RuntimeError(
            f"{fmt}: appsrc device buffers {text.count('APPSRC_CUDA_APPSRC_DEVICE_BUFFER')}"
        )
    if text.count("APPSRC_CUDA_CUDA_DEVICE_ALLOC:") < FRAMES:
        raise RuntimeError(f"{fmt}: expected one device allocation per frame")
    if text.count("APPSRC_CUDA_CUDA_H2D:") < FRAMES:
        raise RuntimeError(f"{fmt}: expected one input upload per frame")
    frames = FRAME_RE.findall(text)
    if len(frames) < FRAMES:
        raise RuntimeError(f"{fmt}: expected {FRAMES} object-count lines, got {len(frames)}")
    if not any(int(objects) > 0 for _, objects, _, _ in frames):
        raise RuntimeError(f"{fmt}: every frame printed Number of objects = 0")
    sink = re.findall(
        r"APPSRC_CUDA_APPSINK mem=(\d+) device=(\d+) objects=(\d+) vehicle=(\d+) person=(\d+) any=(\d+)",
        text,
    )
    if len(sink) < FRAMES:
        raise RuntimeError(f"{fmt}: appsink probe lines {len(sink)}")
    for mem, device_flag, objects, _vehicle, _person, _any in sink:
        if device_flag != "1":
            raise RuntimeError(f"{fmt}: appsink memType {mem} is not CUDA_DEVICE")
    if "End of stream" not in text or "APPSRC_CUDA_APPSINK_EOS" not in text:
        raise RuntimeError(f"{fmt}: missing EOS")
    compiled = COMPILE_RE.findall(text)
    if not compiled:
        raise RuntimeError(f"{fmt}: child log does not name the ONNX compile backend")
    identities = []
    for backend, target in compiled:
        if backend == "migraphx" and target == "gpu":
            identities.append("libmigraphx_c target=gpu")
        else:
            raise RuntimeError(f"{fmt}: ONNX compiled on {backend} target={target}")
    if len(set(identities)) != 1:
        raise RuntimeError(f"{fmt}: compile backend disagreed: {identities}")
    objects = [int(item[1]) for item in frames]
    print(
        f"PASS: {fmt} objects={objects} EOS device_memType "
        f"backend={identities[0]} model_frames={FRAMES} {WIDTH}x{HEIGHT}"
    )


def cpu_check() -> None:
    text = APP_C.read_text()
    shipped = SHIPPED_CFG.read_text()
    if "resnet18_trafficcamnet_pruned.onnx" not in shipped:
        raise RuntimeError("shipped nvinfer config was rewritten")
    if "appsink-device-tee.patch" in text or "appsink_eos" in text:
        raise RuntimeError("appsrc paper-over is still present")
    if "gst_element_link_many (streammux, pgie, nvvidconv2, tee, NULL)" not in text:
        raise RuntimeError("NVIDIA discrete tee order is missing")
    if "gst_element_link_many (streammux, pgie, tee, NULL)" in text:
        raise RuntimeError("discrete tee still leaves the infer branch")
    if (ROOT / "patches/appsink-device-tee.patch").exists():
        raise RuntimeError("appsrc tee patch is still shipped")
    header = (HERE / "cuda_runtime_api.h").read_text()
    for symbol in (
        "cudaMalloc",
        "cudaMemcpy",
        "cudaFree",
        "cudaGetDevice",
        "cudaGetDeviceProperties",
    ):
        if symbol not in header:
            raise RuntimeError(f"shim is missing {symbol}")
    banned = "NvDsInferParse" + "AppsrcCudaFixed"
    if banned in (HERE / "harness.py").read_text() or banned in text:
        raise RuntimeError("stand-in bbox parser is present")
    print("PASS: cpu contract, shipped config unchanged, NVIDIA tee order")


def gpu_accept(build: Path) -> None:
    if os.environ.get("APPSRC_CUDA_ALLOW_GPU") != "1":
        raise RuntimeError("GPU run requires APPSRC_CUDA_ALLOW_GPU=1")
    model = find_model()
    image = find_image()
    print(f"MODEL: {model} sha256={sha256(model)}")
    print(f"IMAGE: {image} sha256={sha256(image)}")
    plugins = build / "gst-plugins"
    if not (plugins / "gstnvinfer.so").is_file():
        raise RuntimeError(f"gstnvinfer.so missing under {plugins}")
    with tempfile.TemporaryDirectory(prefix="appsrc-cuda-") as temp:
        work = Path(temp)
        app = compile_app(build, work)
        write_config(work / "dstest_appsrc_config.txt", model)
        env = os.environ.copy()
        env["GST_PLUGIN_PATH"] = str(plugins)
        env["USE_NEW_NVSTREAMMUX"] = "yes"
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["GST_DEBUG"] = "nvinfer:4"
        env["GST_DEBUG_NO_COLOR"] = "1"
        env["LD_LIBRARY_PATH"] = "/opt/rocm/lib:" + env.get("LD_LIBRARY_PATH", "")
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        env.pop("MAINSTREAM_INFER_PROVIDER", None)
        for fmt in ("RGBA", "NV12", "I420"):
            raw = work / f"input.{fmt.lower()}"
            make_raw(image, fmt, raw)
            cache = work / "mxr" / fmt
            cache.mkdir(parents=True)
            env["MAINSTREAM_MXR_CACHE"] = str(cache)
            env["APPSRC_CUDA_EXPECT_FORMAT"] = fmt
            print(f"RUN: {app.name} {raw.name} {WIDTH} {HEIGHT} {FPS} {fmt}")
            result = subprocess.run(
                [str(app), str(raw), str(WIDTH), str(HEIGHT), str(FPS), fmt],
                cwd=work,
                env=env,
                text=True,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                timeout=900,
                check=False,
            )
            print(result.stdout)
            if result.returncode != 0:
                raise RuntimeError(f"{fmt}: app exited {result.returncode}")
            assert_output(result.stdout, fmt)
    print("AMD_OK issue=448")


def main() -> None:
    parser = argparse.ArgumentParser()
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("cpu-check")
    gpu = sub.add_parser("gpu-accept")
    gpu.add_argument("--build", required=True, type=Path)
    args = parser.parse_args()
    if args.command == "cpu-check":
        cpu_check()
    else:
        gpu_accept(args.build.resolve())


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, subprocess.CalledProcessError, subprocess.TimeoutExpired) as error:
        print(f"FAIL: {error}", file=sys.stderr)
        sys.exit(1)
