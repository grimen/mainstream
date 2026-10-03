#!/usr/bin/env python3
"""Issue #461: unmodified deepstream-custom-tile-config on AMD.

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
APP = ROOT / "src/apps/reference_apps/deepstream-custom-tile-config"
CANVAS_W = 1280
CANVAS_H = 720
TILES = (
    (0, 0.05, 0.05, 0.40, 0.40),
    (1, 0.55, 0.50, 0.35, 0.40),
)
TILE_SPEC = "0:0.05:0.05:0.40:0.40,1:0.55:0.50:0.35:0.40"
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
    """Each custom rectangle must show its source while the gap stays cleared.

    File sources reach nvstreammux as a FIFO, so one output buffer may carry
    two frames of the same source. A later buffer can carry the other source.
    Either buffer proves that source's rectangle and the background gap.
    """
    if len(sources) != len(TILES):
        raise RuntimeError("source count does not match the tile spec")
    if abs(sources[0][0] - sources[1][0]) < MIN_SOURCE_SEPARATION and abs(
        sources[0][1] - sources[1][1]
    ) < MIN_SOURCE_SEPARATION and abs(sources[0][2] - sources[1][2]) < MIN_SOURCE_SEPARATION:
        raise RuntimeError("source colours are not separable")
    found = [None, None]
    same = None
    for index, frame in enumerate(frames):
        if len(frame) != nv12_size(CANVAS_W, CANVAS_H):
            raise RuntimeError(f"frame {index} bytes {len(frame)} != NV12 {CANVAS_W}x{CANVAS_H}")
        if not gap_is_clear(frame):
            continue
        hits = [tile for tile, source in enumerate(sources) if close_yuv(tile_mean(frame, tile), source)]
        for tile in hits:
            if found[tile] is None:
                found[tile] = index
        if len(hits) == len(sources) and same is None:
            same = index
    if found[0] is None or found[1] is None:
        raise RuntimeError(f"missing rectangle evidence frames={found}")
    return found, same


def assert_gap(frame, sources):
    if len(frame) != nv12_size(CANVAS_W, CANVAS_H):
        raise RuntimeError(f"frame bytes {len(frame)} != NV12 {CANVAS_W}x{CANVAS_H}")
    if not default_grid_covers_full_canvas():
        raise RuntimeError("default 2-source grid no longer covers the canvas")
    if abs(sources[0][0] - sources[1][0]) < MIN_SOURCE_SEPARATION and abs(
        sources[0][1] - sources[1][1]
    ) < MIN_SOURCE_SEPARATION and abs(sources[0][2] - sources[1][2]) < MIN_SOURCE_SEPARATION:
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
        luma, u, v = window_mean(frame, CANVAS_W, CANVAS_H, ox + tw // 2 - 16, oy + th // 2 - 16, 32, 32)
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
    layout = (APP / "custom_tiler_layout.c").read_text()
    if "--tiles" not in cfg or "custom-tile-config" not in cfg or "End-of-stream" not in cfg:
        raise RuntimeError("shipped app lost the custom-tile entry point")
    if "0.66f" not in layout or "0.34f" not in layout:
        raise RuntimeError("shipped default tiles no longer describe the full-canvas split")
    red = (81, 90, 240)
    green = (145, 54, 34)
    full = paint_nv12([(0, 0, CANVAS_W, CANVAS_H // 2, red), (0, CANVAS_H // 2, CANVAS_W, CANVAS_H // 2, green)])
    try:
        assert_gap(full, (red, green))
    except RuntimeError:
        pass
    else:
        raise RuntimeError("full-canvas paint satisfied the gap oracle")
    boxes = []
    for norm, colour in zip(TILES, (red, green)):
        ox, oy, tw, th = tile_box(norm)
        boxes.append((ox, oy, tw, th, colour))
    gap = paint_nv12(boxes)
    metrics = assert_gap(gap, (red, green))
    print(
        "CPU_OK issue=461 "
        f"background_fraction={metrics['background_fraction']:.3f} tiles={TILE_SPEC}",
        flush=True,
    )


def compile_app(work: Path) -> Path:
    if not Path("/opt/rocm/include/hip/hip_runtime_api.h").is_file():
        raise RuntimeError("HIP headers are required")
    packages = ["gstreamer-1.0", "gstreamer-video-1.0", "glib-2.0"]
    cflags = subprocess.check_output(["pkg-config", "--cflags", *packages], text=True).split()
    gst_libs = subprocess.check_output(["pkg-config", "--libs", *packages], text=True).split()
    app = work / "deepstream-custom-tile-config"
    objects = []
    guard = work / "cuda_hip_guard.o"
    run(["cc", "-O2", "-c", "-I/opt/rocm/include", str(HERE / "cuda_hip_guard.c"), "-o", str(guard)])
    objects.append(guard)
    for source in ("custom_tiler_cfg.c", "custom_tiler_layout.c"):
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


def assert_runtime(text: str, expect_layout: bool):
    for token in (
        "Decodebin did not pick NVMM",
        "Failed to link",
        "Failed to create",
        "ISSUE_461_CUDA_FAIL",
        "ISSUE_461_PROBE_FAIL",
        "LAYOUT_REJECT",
        "Error:",
    ):
        if token in text:
            raise RuntimeError(f"pipeline failed: {token}")
    if "End-of-stream" not in text:
        raise RuntimeError("missing End-of-stream")
    if "ISSUE_461_DEVICE:" not in text or "integrated=0" not in text or "7900" not in text:
        raise RuntimeError("device line is not the discrete RX 7900 XT")
    if "ISSUE_461_FRAME width=1280 height=720 format=NV12" not in text:
        raise RuntimeError("tiler did not publish a 1280x720 NV12 canvas")
    if "ISSUE_461_BUFFERS n=0" in text:
        raise RuntimeError("tiler produced no buffers")
    if expect_layout and "LAYOUT_OK tiles=2" not in text:
        raise RuntimeError("app did not install the two-tile gap layout")
    if not expect_layout and "LAYOUT_OK" in text:
        raise RuntimeError("default run installed a custom layout")


def gpu_accept(build: Path) -> None:
    if os.environ.get("ISSUE_461_ALLOW_GPU") != "1":
        raise RuntimeError("ISSUE_461_ALLOW_GPU=1 is required")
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
    with tempfile.TemporaryDirectory(prefix="issue-461-") as temp_name:
        work = Path(temp_name)
        red = work / "red.mp4"
        lime = work / "lime.mp4"
        make_clip("red", red)
        make_clip("lime", lime)
        print(f"ISSUE_461_MEDIA red sha256={sha256(red)}", flush=True)
        print(f"ISSUE_461_MEDIA lime sha256={sha256(lime)}", flush=True)
        sources = (source_yuv(red, work, "red"), source_yuv(lime, work, "lime"))
        print(
            "ISSUE_461_SOURCES "
            f"red={sources[0][0]:.1f},{sources[0][1]:.1f},{sources[0][2]:.1f} "
            f"lime={sources[1][0]:.1f},{sources[1][1]:.1f},{sources[1][2]:.1f}",
            flush=True,
        )
        app = compile_app(work)
        probe = compile_probe(work)
        default_text = play(app, probe, (red, lime), plugins, work / "default", "")
        assert_runtime(default_text, expect_layout=False)
        try:
            prove_tiles(load_frames(work / "default"), sources)
        except RuntimeError as exc:
            print(f"ISSUE_461_DEFAULT_REJECTED {exc}", flush=True)
        else:
            raise RuntimeError("default grid satisfied the gap oracle")
        gap_text = play(app, probe, (red, lime), plugins, work / "gap", TILE_SPEC)
        assert_runtime(gap_text, expect_layout=True)
        gap_frames = load_frames(work / "gap")
        for index, frame in enumerate(gap_frames):
            fraction = background_fraction(frame, CANVAS_W, CANVAS_H)
            y0, _u0, _v0 = tile_mean(frame, 0)
            y1, _u1, _v1 = tile_mean(frame, 1)
            print(
                f"ISSUE_461_SCAN i={index} background_fraction={fraction:.3f} "
                f"tile0_y={y0:.1f} tile1_y={y1:.1f}",
                flush=True,
            )
        found, same = prove_tiles(gap_frames, sources)
        shown = gap_frames[same if same is not None else found[0]]
        fraction = background_fraction(shown, CANVAS_W, CANVAS_H)
        print(
            "ISSUE_461_PIXELS "
            f"canvas={CANVAS_W}x{CANVAS_H} "
            f"background_fraction={fraction:.3f} "
            f"tile0_frame={found[0]} tile1_frame={found[1]} "
            f"same_frame={same if same is not None else -1} "
            f"tile0_y={tile_mean(gap_frames[found[0]], 0)[0]:.1f} "
            f"tile1_y={tile_mean(gap_frames[found[1]], 1)[0]:.1f}",
            flush=True,
        )
    print("AMD_OK issue=461")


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
        print(f"ISSUE_461_FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
