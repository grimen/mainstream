#!/usr/bin/env python3
"""Unmodified deepstream-image-decode-test on AMD."""

import argparse
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
# Link flags the build's static archives need outside CMake (--coverage in a
# coverage build, so __gcov_init resolves). Set by CTest.
ARCHIVE_LDFLAGS = os.environ.get("MAINSTREAM_ARCHIVE_LDFLAGS", "").split()
ROOT = HERE.parents[2]
APP_C = ROOT / "src/apps/sample_apps/deepstream-image-decode-test/deepstream_image_decode_app.c"
SHIPPED_CONFIG = (
    ROOT / "src/apps/sample_apps/deepstream-image-decode-test/dstest_image_decode_pgie_config.txt"
)
PERSON = ROOT / "tests/apps/sample_test1/person_clip.jpg"
FRAME_RE = re.compile(
    r"Frame Number = (\d+) Number of objects = (\d+) Vehicle Count = (\d+) Person Count = (\d+)"
)


def run(command, **kwargs):
    result = subprocess.run(command, text=True, **kwargs)
    if result.returncode != 0:
        raise RuntimeError(f"command failed ({result.returncode}): {' '.join(map(str, command))}")
    return result


def find_model() -> Path:
    explicit = os.environ.get("IMAGE_DECODE_MODEL")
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
            Path.home() / "Dev/mainstream-models/tests/models",
        ]
    )
    for root in roots:
        candidate = root / "yolo11n.onnx"
        if candidate.is_file():
            return candidate
    raise RuntimeError("MODEL_MISSING yolo11n.onnx")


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
        + "\n"
    )


def libraries(build: Path) -> list[Path]:
    names = ("nvdsgst_meta", "nvds_meta", "nvbufsurface")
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
    packages = ["gstreamer-1.0", "gstreamer-video-1.0"]
    cflags = subprocess.check_output(["pkg-config", "--cflags", *packages], text=True).split()
    gst_libs = subprocess.check_output(["pkg-config", "--libs", *packages], text=True).split()
    drm_libs = subprocess.check_output(
        ["pkg-config", "--libs", "libdrm", "libva", "libva-drm", "gbm", "egl"], text=True
    ).split()
    app = work / "deepstream-image-decode-app"
    command = [
        "cc",
        "-O2",
        f"-I{HERE}",
        f"-I{ROOT / 'includes'}",
        "-I/opt/rocm/include",
        *cflags,
        str(APP_C),
        str(HERE / "nvmessage.c"),
        str(HERE / "cuda_hip_guard.c"),
        str(HERE / "event_observer.c"),
        "-Wl,--wrap=gst_element_factory_make",
        "-Wl,--start-group",
        *map(str, libs),
        "-Wl,--end-group",
        *gst_libs,
        *drm_libs,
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


def make_still(dest: Path) -> None:
    run(
        [
            "gst-launch-1.0",
            "-e",
            "videotestsrc",
            "num-buffers=1",
            "!",
            "video/x-raw,format=I420,width=320,height=240,framerate=1/1",
            "!",
            "jpegenc",
            "!",
            "filesink",
            f"location={dest}",
        ]
    )


def make_mjpeg(dest: Path) -> None:
    run(
        [
            "gst-launch-1.0",
            "-e",
            "videotestsrc",
            "num-buffers=4",
            "!",
            "video/x-raw,format=I420,width=320,height=240,framerate=30/1",
            "!",
            "jpegenc",
            "!",
            "qtmux",
            "!",
            "filesink",
            f"location={dest}",
        ]
    )


def frame_stats(text: str) -> tuple[int, int]:
    frames = list(FRAME_RE.finditer(text))
    objects = sum(int(match.group(2)) for match in frames)
    return len(frames), objects


def assert_case(text: str, frames_expected: int, need_objects: bool) -> tuple[int, int]:
    fail_tokens = (
        "ERROR from element",
        "Decodebin did not pick nvidia decoder plugin",
        "Decodebin pad has no video caps",
        "Elements could not be linked",
        "One element could not be created",
        "Failed to create",
        "Failed to link",
        "IMAGE_DECODE_FAIL",
        "IMAGE_DECODE_CUDA_FAIL",
    )
    for token in fail_tokens:
        if token in text:
            raise RuntimeError(f"log contains {token}")
    if "End of stream" not in text:
        raise RuntimeError("pipeline did not reach EOS")
    if "IMAGE_DECODE_DEVICE: name=" not in text or "integrated=0" not in text:
        raise RuntimeError("discrete GPU was not reported")
    if "7900" not in text:
        raise RuntimeError("device is not the RX 7900 XT")
    if "factory=nvjpegdec" not in text:
        raise RuntimeError("decodebin did not select nvjpegdec")
    if "factory=vajpegdec" not in text:
        raise RuntimeError("nvjpegdec did not select vajpegdec")
    frames, objects = frame_stats(text)
    if frames != frames_expected:
        raise RuntimeError(f"frame count {frames} != {frames_expected}")
    if need_objects and objects < 1:
        raise RuntimeError("person image produced no detections")
    return frames, objects


def play(app: Path, media: Path, plugins: Path, work: Path) -> str:
    env = os.environ.copy()
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["GST_PLUGIN_PATH"] = str(plugins)
    env.pop("MAINSTREAM_CPU_NVMM_ALIAS", None)
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    proc = subprocess.run(
        [str(app), str(media)],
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
    return text


def gpu_accept(build: Path) -> None:
    if os.environ.get("IMAGE_DECODE_ALLOW_GPU") != "1":
        raise RuntimeError("IMAGE_DECODE_ALLOW_GPU=1 is required")
    plugins = build / "gst-plugins"
    for name in ("gstnvimage.so", "gstnvinfer.so", "gstnveglglessink.so", "gstnvvideoconvert.so"):
        if not (plugins / name).is_file():
            raise RuntimeError(f"{name} is not built")
    if not PERSON.is_file():
        raise RuntimeError(f"IMAGE_MISSING {PERSON}")
    model = find_model()
    with tempfile.TemporaryDirectory(prefix="image-decode-") as temp_name:
        work = Path(temp_name)
        write_config(work / "dstest_image_decode_pgie_config.txt", model)
        still = work / "still.jpg"
        clip = work / "grid.mp4"
        make_still(still)
        make_mjpeg(clip)
        app = compile_app(build, work)
        cases = (
            ("person", PERSON, 1, True),
            ("still", still, 1, False),
            ("mjpeg", clip, 4, False),
        )
        for label, media, frames_expected, need_objects in cases:
            text = play(app, media, plugins, work)
            frames, objects = assert_case(text, frames_expected, need_objects)
            print(
                f"IMAGE_DECODE_CASE {label} frames={frames} objects={objects} "
                "decoder=nvjpegdec inner=vajpegdec",
                flush=True,
            )
    print("AMD_OK issue=451")


def cpu_check() -> None:
    app = APP_C.read_text()
    shipped = SHIPPED_CONFIG.read_text()
    if "uridecodebin" not in app or "cudaGetDevice" not in app:
        raise RuntimeError("image-decode sample was replaced")
    if "nvjpegdec outputs system-memory" in app or "jpeg-pad.patch" in app:
        raise RuntimeError("jpeg pad paper-over is still present")
    if "gst_caps_features_contains (features, GST_CAPS_FEATURES_NVMM)" not in app:
        raise RuntimeError("NVIDIA NVMM link check is missing")
    if "memory:SystemMemory" in app or "memory:VAMemory" in app:
        raise RuntimeError("image-decode app still accepts a non-NVMM pad")
    if (ROOT / "patches/jpeg-pad.patch").exists():
        raise RuntimeError("image-decode jpeg pad patch is still shipped")
    if "resnet18_trafficcamnet_pruned.onnx" not in shipped:
        raise RuntimeError("shipped image-decode config was replaced")
    if "onnx-file=/opt/nvidia/deepstream/" not in shipped:
        raise RuntimeError("shipped config no longer points at the NVIDIA model path")
    print("CPU_OK issue=451")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("mode", choices=("cpu-check", "gpu-accept"))
    parser.add_argument("--build", type=Path)
    args = parser.parse_args()
    if args.mode == "cpu-check":
        cpu_check()
    else:
        if not args.build:
            raise SystemExit("--build is required")
        gpu_accept(args.build)


if __name__ == "__main__":
    main()
