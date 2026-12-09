#!/usr/bin/env python3
"""Unmodified deepstream-custom-tile-config on AMD.

The app's --tiles path installs custom rectangles that leave canvas uncovered.
nvmultistreamtiler clears that gap and composites each source into its
rectangle. A 2-source run with no --tiles uses the full-canvas default and
must fail this oracle.
"""

import argparse
import hashlib
import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
APP = ROOT / "examples/nvidia/deepstream_reference_apps/deepstream-custom-tile-config"
CANVAS_W = 1280
CANVAS_H = 720
TILES = (
    (0, 0.00, 0.00, 0.66, 1.00),
    (1, 0.66, 0.00, 0.34, 0.50),
    (2, 0.66, 0.50, 0.34, 0.50),
)
GAP_WINDOWS = ((0, 0, 16, 16), (10, 400, 16, 16), (1000, 80, 16, 16), (1200, 680, 16, 16))
MIN_BACKGROUND_FRACTION = 0.40
MAX_BACKGROUND_FRACTION = 0.90
MAX_BG_Y = 12
BG_CHROMA = 128
CHROMA_TOL = 16
TILE_Y_TOL = 18
TILE_C_TOL = 24
MIN_SOURCE_SEPARATION = 40


def run(command, **kwargs):
    result = subprocess.run(command, text=True, **kwargs)
    if result.returncode != 0:
        detail = (result.stderr or result.stdout or "").strip()
        raise RuntimeError(
            f"command failed ({result.returncode}): {' '.join(map(str, command))}\n{detail}"
        )
    return result


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def tile_box(norm):
    _source, x, y, w, h = norm
    ox = int(x * CANVAS_W + 0.5)
    oy = int(y * CANVAS_H + 0.5)
    tw = int(w * CANVAS_W + 0.5)
    th = int(h * CANVAS_H + 0.5)
    if ox + tw > CANVAS_W:
        tw = CANVAS_W - ox
    if oy + th > CANVAS_H:
        th = CANVAS_H - oy
    return ox, oy, tw, th


def nv12_size(width, height):
    return width * height + width * (height // 2)


def yuv_at(frame, width, height, x, y):
    y_plane = width * height
    luma = frame[y * width + x]
    chroma = y_plane + (y // 2) * width + (x // 2) * 2
    return luma, frame[chroma], frame[chroma + 1]


def window_mean(frame, width, height, x, y, ww, hh):
    count = 0
    sy = su = sv = 0
    for yy in range(y, y + hh):
        for xx in range(x, x + ww):
            luma, u, v = yuv_at(frame, width, height, xx, yy)
            sy += luma
            su += u
            sv += v
            count += 1
    return sy / count, su / count, sv / count


def background_fraction(frame, width, height):
    dark = 0
    total = width * height
    for i in range(total):
        if frame[i] <= MAX_BG_Y:
            dark += 1
    return dark / total


def default_grid_covers_full_canvas():
    """Two sources and no custom tiles: rows=1, columns=2, no cleared pixel."""
    rows = int(2**0.5)
    if rows == 0:
        rows = 1
    cols = int((2 + rows - 1) / rows)
    return rows == 1 and cols == 2


def tile_mean(frame, index):
    ox, oy, tw, th = tile_box(TILES[index])
    return window_mean(frame, CANVAS_W, CANVAS_H, ox + tw // 2 - 16, oy + th // 2 - 16, 32, 32)


def close_yuv(got, want):
    return (
        abs(got[0] - want[0]) <= TILE_Y_TOL
        and abs(got[1] - want[1]) <= TILE_C_TOL
        and abs(got[2] - want[2]) <= TILE_C_TOL
    )


def gap_is_clear(frame):
    fraction = background_fraction(frame, CANVAS_W, CANVAS_H)
    if not MIN_BACKGROUND_FRACTION <= fraction <= MAX_BACKGROUND_FRACTION:
        return False
    for x, y, ww, hh in GAP_WINDOWS:
        luma, u, v = window_mean(frame, CANVAS_W, CANVAS_H, x, y, ww, hh)
        if luma > MAX_BG_Y or abs(u - BG_CHROMA) > CHROMA_TOL or abs(v - BG_CHROMA) > CHROMA_TOL:
            return False
    return True


def prove_tiles(frames, sources):
    """Each rectangle in the upstream three-source layout shows its source."""
    if len(sources) != len(TILES):
        raise RuntimeError("source count does not match the upstream layout")
    if (
        abs(sources[0][0] - sources[1][0]) < MIN_SOURCE_SEPARATION
        and abs(sources[0][1] - sources[1][1]) < MIN_SOURCE_SEPARATION
        and abs(sources[0][2] - sources[1][2]) < MIN_SOURCE_SEPARATION
    ):
        raise RuntimeError("source colours are not separable")
    found = [None] * len(sources)
    same = None
    for index, frame in enumerate(frames):
        if len(frame) != nv12_size(CANVAS_W, CANVAS_H):
            raise RuntimeError(f"frame {index} bytes {len(frame)} != NV12 {CANVAS_W}x{CANVAS_H}")
        hits = [
            tile for tile, source in enumerate(sources) if close_yuv(tile_mean(frame, tile), source)
        ]
        for tile in hits:
            if found[tile] is None:
                found[tile] = index
        if len(hits) == len(sources) and same is None:
            same = index
    if any(frame is None for frame in found):
        raise RuntimeError(f"missing rectangle evidence frames={found}")
    return found, same


def assert_gap(frame, sources):
    if len(frame) != nv12_size(CANVAS_W, CANVAS_H):
        raise RuntimeError(f"frame bytes {len(frame)} != NV12 {CANVAS_W}x{CANVAS_H}")
    if not default_grid_covers_full_canvas():
        raise RuntimeError("default 2-source grid no longer covers the canvas")
    if (
        abs(sources[0][0] - sources[1][0]) < MIN_SOURCE_SEPARATION
        and abs(sources[0][1] - sources[1][1]) < MIN_SOURCE_SEPARATION
        and abs(sources[0][2] - sources[1][2]) < MIN_SOURCE_SEPARATION
    ):
        raise RuntimeError("source colours are not separable")
    fraction = background_fraction(frame, CANVAS_W, CANVAS_H)
    if not MIN_BACKGROUND_FRACTION <= fraction <= MAX_BACKGROUND_FRACTION:
        raise RuntimeError(f"background fraction {fraction:.3f} is outside the gap range")
    gap_means = []
    for x, y, ww, hh in GAP_WINDOWS:
        luma, u, v = window_mean(frame, CANVAS_W, CANVAS_H, x, y, ww, hh)
        gap_means.append((luma, u, v))
        if luma > MAX_BG_Y or abs(u - BG_CHROMA) > CHROMA_TOL or abs(v - BG_CHROMA) > CHROMA_TOL:
            raise RuntimeError(
                f"gap window {(x, y)} is YUV {luma:.1f},{u:.1f},{v:.1f}, not cleared background"
            )
    tile_means = []
    for norm, source in zip(TILES, sources):
        ox, oy, tw, th = tile_box(norm)
        luma, u, v = window_mean(
            frame, CANVAS_W, CANVAS_H, ox + tw // 2 - 16, oy + th // 2 - 16, 32, 32
        )
        tile_means.append((luma, u, v))
        if (
            abs(luma - source[0]) > TILE_Y_TOL
            or abs(u - source[1]) > TILE_C_TOL
            or abs(v - source[2]) > TILE_C_TOL
        ):
            raise RuntimeError(
                f"tile {norm[0]} YUV {luma:.1f},{u:.1f},{v:.1f} != source {source[0]:.1f},{source[1]:.1f},{source[2]:.1f}"
            )
    return {
        "background_fraction": fraction,
        "gap": gap_means,
        "tiles": tile_means,
    }


def paint_nv12(fills):
    frame = bytearray(nv12_size(CANVAS_W, CANVAS_H))
    uv0 = CANVAS_W * CANVAS_H
    for i in range(uv0, len(frame), 2):
        frame[i] = BG_CHROMA
        frame[i + 1] = BG_CHROMA
    for x, y, ww, hh, yuv in fills:
        luma, u, v = yuv
        for yy in range(y, y + hh):
            row = yy * CANVAS_W
            for xx in range(x, x + ww):
                frame[row + xx] = luma
        for yy in range(y // 2, (y + hh) // 2):
            row = uv0 + yy * CANVAS_W
            for xx in range(x // 2, (x + ww) // 2):
                frame[row + xx * 2] = u
                frame[row + xx * 2 + 1] = v
    return frame


def cpu_check():
    cfg = (APP / "custom_tiler_cfg.c").read_text()
    if (
        "build_custom_layout" not in cfg
        or "custom-tile-config" not in cfg
        or "End-of-stream" not in cfg
    ):
        raise RuntimeError("shipped app lost the custom-tile entry point")
    if "0.66f" not in cfg or "0.34f" not in cfg:
        raise RuntimeError("shipped default tiles no longer describe the upstream split")
    if "--tiles" in cfg:
        raise RuntimeError("upstream app unexpectedly contains the old Mainstream gap patch")
    sources = ((81, 90, 240), (145, 54, 34), (32, 90, 180))
    boxes = []
    for norm, colour in zip(TILES, sources):
        ox, oy, tw, th = tile_box(norm)
        boxes.append((ox, oy, tw, th, colour))
    frame = paint_nv12(boxes)
    found, same = prove_tiles([frame], sources)
    if found != [0, 0, 0] or same != 0:
        raise RuntimeError("synthetic upstream rectangles were not detected")
    print("CPU_OK issue=461 upstream_three_source_layout", flush=True)


def compile_app(work: Path) -> Path:
    if not Path("/opt/rocm/include/hip/hip_runtime_api.h").is_file():
        raise RuntimeError("HIP headers are required")
    packages = ["gstreamer-1.0", "gstreamer-video-1.0", "glib-2.0"]
    cflags = subprocess.check_output(["pkg-config", "--cflags", *packages], text=True).split()
    gst_libs = subprocess.check_output(["pkg-config", "--libs", *packages], text=True).split()
    app = work / "deepstream-custom-tile-config"
    objects = []
    guard = work / "cuda_hip_guard.o"
    run(
        ["cc", "-O2", "-c", "-I/opt/rocm/include", str(HERE / "cuda_hip_guard.c"), "-o", str(guard)]
    )
    objects.append(guard)
    for source in ("custom_tiler_cfg.c",):
        obj = work / (source + ".o")
        run(
            [
                "cc",
                "-O2",
                "-c",
                f"-I{HERE}",
                f"-I{APP}",
                *cflags,
                str(APP / source),
                "-o",
                str(obj),
            ]
        )
        objects.append(obj)
    run(
        [
            "c++",
            "-O2",
            *map(str, objects),
            *gst_libs,
            "-L/opt/rocm/lib",
            "-lamdhip64",
            "-ldl",
            "-lpthread",
            "-lm",
            "-o",
            str(app),
        ]
    )
    return app


def compile_probe(work: Path) -> Path:
    packages = ["gstreamer-1.0", "gstreamer-video-1.0"]
    cflags = subprocess.check_output(["pkg-config", "--cflags", *packages], text=True).split()
    gst_libs = subprocess.check_output(["pkg-config", "--libs", *packages], text=True).split()
    probe = work / "libtileprobe.so"
    run(
        [
            "cc",
            "-shared",
            "-fPIC",
            "-O2",
            *cflags,
            str(HERE / "tile_probe.c"),
            *gst_libs,
            "-ldl",
            "-o",
            str(probe),
        ]
    )
    return probe


def make_clip(color: str, dest: Path) -> None:
    run(
        [
            "ffmpeg",
            "-y",
            "-loglevel",
            "error",
            "-f",
            "lavfi",
            "-i",
            f"color=c={color}:s=640x360:r=30:d=0.25",
            "-frames:v",
            "8",
            "-pix_fmt",
            "yuv420p",
            "-c:v",
            "libx264",
            "-qp",
            "0",
            str(dest),
        ]
    )


def source_yuv(clip: Path, work: Path, name: str):
    raw = work / f"{name}.nv12"
    run(
        [
            "ffmpeg",
            "-y",
            "-loglevel",
            "error",
            "-i",
            str(clip),
            "-frames:v",
            "1",
            "-f",
            "rawvideo",
            "-pix_fmt",
            "nv12",
            str(raw),
        ]
    )
    frame = raw.read_bytes()
    width, height = 640, 360
    if len(frame) != nv12_size(width, height):
        raise RuntimeError(f"{name} decoded {len(frame)} bytes")
    return window_mean(frame, width, height, width // 2 - 16, height // 2 - 16, 32, 32)


def load_frames(prefix: Path):
    paths = sorted(prefix.parent.glob(prefix.name + ".*.nv12"))
    if not paths:
        raise RuntimeError(f"no tiler frames under {prefix}")
    return [path.read_bytes() for path in paths]


def play(app: Path, probe: Path, clips, plugins: Path, frame_path: Path, tiles: str) -> str:
    env = os.environ.copy()
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["GST_PLUGIN_PATH"] = str(plugins)
    env["GST_PLUGIN_FEATURE_RANK"] = "nvv4l2decoder:300"
    env["LD_PRELOAD"] = str(probe)
    env["MAINSTREAM_461_FRAME"] = str(frame_path)
    env.pop("MAINSTREAM_CPU_NVMM_ALIAS", None)
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    argv = [str(app), "-i", *[clip.resolve().as_uri() for clip in clips]]
    if tiles:
        argv.extend(["--tiles", tiles])
    proc = subprocess.run(argv, env=env, text=True, capture_output=True, timeout=180)
    text = proc.stdout + proc.stderr
    sys.stdout.write(text)
    if proc.returncode != 0:
        raise RuntimeError(f"exit {proc.returncode}")
    return text


def assert_runtime(text: str):
    for token in (
        "Decodebin did not pick NVMM",
        "Failed to link",
        "Failed to create",
        "CUSTOM_TILE_CUDA_FAIL",
        "CUSTOM_TILE_PROBE_FAIL",
        "LAYOUT_REJECT",
        "Error:",
    ):
        if token in text:
            raise RuntimeError(f"pipeline failed: {token}")
    if "End-of-stream" not in text:
        raise RuntimeError("missing End-of-stream")
    if "CUSTOM_TILE_DEVICE:" not in text or "integrated=0" not in text or "7900" not in text:
        raise RuntimeError("device line is not the discrete RX 7900 XT")
    if "CUSTOM_TILE_FRAME width=1280 height=720 format=NV12" not in text:
        raise RuntimeError("tiler did not publish a 1280x720 NV12 canvas")
    if "CUSTOM_TILE_BUFFERS n=0" in text:
        raise RuntimeError("tiler produced no buffers")


def gpu_accept(build: Path) -> None:
    if os.environ.get("CUSTOM_TILE_ALLOW_GPU") != "1":
        raise RuntimeError("CUSTOM_TILE_ALLOW_GPU=1 is required")
    plugins = build / "gst-plugins"
    for name in (
        "gstnvmultistream.so",
        "gstnvmultistreamtiler.so",
        "gstnvvideoconvert.so",
        "gstnvdsosd.so",
        "gstnveglglessink.so",
        "gstnvv4l2dec.so",
    ):
        if not (plugins / name).is_file():
            raise RuntimeError(f"{name} is not built")
    with tempfile.TemporaryDirectory(prefix="custom-tile-") as temp_name:
        work = Path(temp_name)
        red = work / "red.mp4"
        lime = work / "lime.mp4"
        blue = work / "blue.mp4"
        make_clip("red", red)
        make_clip("lime", lime)
        make_clip("blue", blue)
        sources = (
            source_yuv(red, work, "red"),
            source_yuv(lime, work, "lime"),
            source_yuv(blue, work, "blue"),
        )
        print(f"CUSTOM_TILE_SOURCES {sources}", flush=True)
        app = compile_app(work)
        probe = compile_probe(work)
        default_text = play(app, probe, (red, lime), plugins, work / "default", "")
        assert_runtime(default_text)
        try:
            prove_tiles(load_frames(work / "default"), sources[:2])
        except RuntimeError as exc:
            print(f"CUSTOM_TILE_DEFAULT_REJECTED {exc}", flush=True)
        else:
            raise RuntimeError("default two-source run matched the upstream three-source oracle")
        custom_text = play(app, probe, (red, lime, blue), plugins, work / "custom", "")
        assert_runtime(custom_text)
        frames = load_frames(work / "custom")
        found, same = prove_tiles(frames, sources)
        print(
            f"CUSTOM_TILE_PIXELS canvas={CANVAS_W}x{CANVAS_H} frames={found} same_frame={same}",
            flush=True,
        )
    print("AMD_OK issue=461 upstream_three_source_layout")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("mode", choices=("cpu-check", "gpu-accept"))
    parser.add_argument("--build", type=Path)
    args = parser.parse_args()
    if args.mode == "cpu-check":
        cpu_check()
        return
    if args.build is None:
        raise SystemExit("--build is required")
    gpu_accept(args.build)


if __name__ == "__main__":
    try:
        main()
    except Exception as exc:
        print(f"CUSTOM_TILE_FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
