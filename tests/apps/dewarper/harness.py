#!/usr/bin/env python3
"""Unmodified deepstream-dewarper-test on AMD."""

import argparse
import math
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
APP_C = ROOT / "src/apps/sample_apps/deepstream-dewarper-test/deepstream_dewarper_test.c"
SHIPPED_CONFIG = ROOT / "src/apps/sample_apps/deepstream-dewarper-test/config_dewarper.txt"
GOLDEN = HERE / "golden" / "dewarp0.rgba"
# Element defaults when the shipped config omits output-width/height.
# dewarper_cfg.c gst_nv_dewarper_cfg_init.
DEFAULT_WIDTH = 960
DEFAULT_HEIGHT = 752
PSNR_MIN = 40.0


def run(command, **kwargs):
    result = subprocess.run(command, text=True, **kwargs)
    if result.returncode != 0:
        raise RuntimeError(f"command failed ({result.returncode}): {' '.join(command)}")
    return result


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
    app = work / "deepstream-dewarper-app"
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


def surface_groups(text: str) -> list[int]:
    types = []
    current = None
    for line in text.splitlines():
        stripped = line.strip()
        if re.fullmatch(r"\[surface\d+\]", stripped):
            if current is not None:
                types.append(current)
            current = None
            continue
        match = re.fullmatch(r"projection-type=(\d+)", stripped)
        if match and current is None:
            current = int(match.group(1))
    if current is not None:
        types.append(current)
    return types


def output_size(text: str) -> tuple[int, int]:
    width = height = None
    in_property = False
    for line in text.splitlines():
        stripped = line.strip()
        if stripped.startswith("[") and stripped.endswith("]"):
            in_property = stripped == "[property]"
            continue
        if not in_property:
            continue
        if stripped.startswith("output-width="):
            width = int(stripped.split("=", 1)[1])
        elif stripped.startswith("output-height="):
            height = int(stripped.split("=", 1)[1])
    return (width if width else DEFAULT_WIDTH, height if height else DEFAULT_HEIGHT)


def psnr(left: bytes, right: bytes) -> float:
    if len(left) != len(right) or not left:
        raise RuntimeError(f"frame size mismatch {len(left)} vs {len(right)}")
    error = 0
    for a, b in zip(left, right):
        delta = a - b
        error += delta * delta
    mean = error / len(left)
    if mean == 0:
        return 99.0
    return 10.0 * math.log10((255.0 * 255.0) / mean)


def make_clip(dest: Path) -> None:
    run(
        [
            "ffmpeg",
            "-y",
            "-loglevel",
            "error",
            "-f",
            "lavfi",
            "-i",
            "testsrc=size=640x480:rate=30",
            "-frames:v",
            "4",
            "-c:v",
            "libx264",
            "-pix_fmt",
            "yuv420p",
            str(dest),
        ]
    )


def parse_frames(text: str) -> list[dict]:
    frames = []
    pattern = re.compile(
        r"DEWARPER_DEWARP w=(\d+) h=(\d+) surfaces=(\d+) mem=(-?\d+) source=(\d+) types=([0-9,]*)"
    )
    for match in pattern.finditer(text):
        frames.append(
            {
                "w": int(match.group(1)),
                "h": int(match.group(2)),
                "surfaces": int(match.group(3)),
                "mem": int(match.group(4)),
                "source": int(match.group(5)),
                "types": match.group(6),
            }
        )
    return frames


def assert_output(text: str, dump: Path, write_golden: bool) -> None:
    fail_tokens = (
        "ERROR from element",
        "Decodebin did not pick nvidia decoder plugin",
        "Elements could not be linked",
        "One element could not be created",
        "Failed to create",
        "Failed to link",
        "DEWARPER_FAIL",
        "DEWARPER_CUDA_FAIL",
    )
    for token in fail_tokens:
        if token in text:
            raise RuntimeError(f"log contains {token}")
    if "End of stream" not in text:
        raise RuntimeError("pipeline did not reach EOS")
    if "DEWARPER_DEVICE: name=" not in text or "integrated=0" not in text:
        raise RuntimeError("discrete GPU was not reported")
    if "7900" not in text and "Navi" not in text and "gfx1100" not in text:
        raise RuntimeError("device is not the RX 7900 XT")
    config = SHIPPED_CONFIG.read_text()
    types = surface_groups(config)
    width, height = output_size(config)
    if len(types) < 1:
        raise RuntimeError("shipped config has no surfaces")
    expected_types = ",".join(str(item) for item in types)
    frames = parse_frames(text)
    if not frames:
        raise RuntimeError("nvdewarper produced no frames")
    for frame in frames:
        if frame["w"] != width or frame["h"] != height:
            raise RuntimeError(f"output size {frame['w']}x{frame['h']} != {width}x{height}")
        if frame["surfaces"] != len(types):
            raise RuntimeError(f"surface count {frame['surfaces']} != {len(types)}")
        if frame["types"] != expected_types:
            raise RuntimeError(f"surface types {frame['types']} != {expected_types}")
        if frame["mem"] != 2:
            raise RuntimeError(f"dewarp surface memType {frame['mem']} is not CUDA_DEVICE")
        if frame["source"] != 0:
            raise RuntimeError(f"source id {frame['source']} != 0")
    if not dump.is_file():
        raise RuntimeError("first dewarped frame was not dumped")
    raw = dump.read_bytes()
    if len(raw) != width * height * 4:
        raise RuntimeError(f"dumped frame is {len(raw)} bytes")
    if write_golden:
        GOLDEN.parent.mkdir(parents=True, exist_ok=True)
        GOLDEN.write_bytes(raw)
        print(f"WROTE_GOLDEN {GOLDEN} bytes={len(raw)}")
        return
    if not GOLDEN.is_file():
        raise RuntimeError("GOLDEN_MISSING")
    score = psnr(raw, GOLDEN.read_bytes())
    print(
        f"PASS frames={len(frames)} surfaces={len(types)} size={width}x{height} "
        f"mem=2 psnr={score:.2f}"
    )
    if score < PSNR_MIN:
        raise RuntimeError(f"PSNR {score:.2f} is below {PSNR_MIN}")


def gpu_accept(build: Path, write_golden: bool) -> None:
    if os.environ.get("DEWARPER_ALLOW_GPU") != "1":
        raise RuntimeError("DEWARPER_ALLOW_GPU=1 is required")
    plugins = build / "gst-plugins"
    if not (plugins / "gstnvdewarper.so").is_file():
        raise RuntimeError("gstnvdewarper.so is not built")
    with tempfile.TemporaryDirectory(prefix="dewarper-") as temp_name:
        work = Path(temp_name)
        clip = work / "grid.mp4"
        dump = work / "frame0.rgba"
        make_clip(clip)
        app = compile_app(build, work)
        env = os.environ.copy()
        env["HIP_VISIBLE_DEVICES"] = "0"
        env["GST_PLUGIN_PATH"] = str(plugins)
        env["DEWARPER_DUMP"] = str(dump)
        env.pop("MAINSTREAM_CPU_NVMM_ALIAS", None)
        env.pop("DISPLAY", None)
        env.pop("WAYLAND_DISPLAY", None)
        proc = subprocess.run(
            [str(app), "--config", str(SHIPPED_CONFIG), "--sink", "1", clip.resolve().as_uri(), "0"],
            cwd=work,
            env=env,
            text=True,
            capture_output=True,
            timeout=900,
        )
        sys.stdout.write(proc.stdout)
        sys.stdout.write(proc.stderr)
        if proc.returncode != 0:
            raise RuntimeError(f"exit {proc.returncode}")
        assert_output(proc.stdout + proc.stderr, dump, write_golden)
    if not write_golden:
        print("AMD_OK issue=450")


def cpu_check() -> None:
    app = APP_C.read_text()
    shipped = SHIPPED_CONFIG.read_text()
    cfg = (ROOT / "src/libs/gstelements/dewarper/dewarper_cfg.c").read_text()
    if "aisle-calibration-file=" not in shipped or "[surface3]" not in shipped:
        raise RuntimeError("shipped dewarper config was replaced")
    if "output-width=" in shipped or "output-height=" in shipped:
        raise RuntimeError("shipped config grew an output size this test does not expect")
    if len(surface_groups(shipped)) != 4:
        raise RuntimeError("shipped config does not describe 4 surfaces")
    if "uridecodebin" not in app or "cudaGetDevice" not in app:
        raise RuntimeError("dewarper sample was replaced")
    if "memory:VAMemory" in app or "vamemory-pad.patch" in app or '"va-memory"' in app:
        raise RuntimeError("VAMemory pad paper-over is still present")
    if "gst_caps_features_contains (features, GST_CAPS_FEATURES_NVMM)" not in app:
        raise RuntimeError("NVIDIA NVMM link check is missing")
    if (ROOT / "patches/vamemory-pad.patch").exists():
        raise RuntimeError("dewarper VAMemory patch is still shipped")
    if "cfg->output_width = 960" not in cfg or "cfg->output_height = 752" not in cfg:
        raise RuntimeError("dewarper output defaults moved")
    if "num-surfaces-per-frame" not in app:
        raise RuntimeError("sample no longer publishes surface count to the mux")
    print("CPU_OK issue=450")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("mode", choices=("cpu-check", "gpu-accept", "write-golden"))
    parser.add_argument("--build", type=Path)
    args = parser.parse_args()
    if args.mode == "cpu-check":
        cpu_check()
    else:
        if not args.build:
            raise SystemExit("--build is required")
        gpu_accept(args.build, write_golden=args.mode == "write-golden")


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"FAIL {exc}", file=sys.stderr)
        sys.exit(1)
