#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""Run the unmodified anomaly app on the RX 7900 XT.

The display GPU on this host is the Radeon 780M (renderD129, gfx1103).
Acceptance identity is read from renderD128 sysfs and rocminfo: vendor
0x1002, device 0x744c, gfx1100. HIP_VISIBLE_DEVICES=0 is set only on the
app child, which makes that card HIP device 0. The shipped NVIDIA config
stays untouched. The run directory supplies dsanomaly_pgie_config.txt.
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[2]
MANIFEST_PATH = ROOT / "tests/fixtures/flow_anomaly/manifest.json"
APP_C = ROOT / (
    "src/apps/reference_apps/anomaly/apps/deepstream-anomaly-detection-test/"
    "deepstream_anomaly_detection_test.c"
)
SHIPPED_CFG = ROOT / (
    "src/apps/reference_apps/anomaly/apps/deepstream-anomaly-detection-test/"
    "dsanomaly_pgie_config.txt"
)
PLUGIN_DIR = ROOT / "src/apps/reference_apps/anomaly/plugins/gst-dsdirection"
# Link flags the build's static archives need outside CMake (--coverage in a
# coverage build, so __gcov_init resolves). Set by CTest.
ARCHIVE_LDFLAGS = os.environ.get("MAINSTREAM_ARCHIVE_LDFLAGS", "").split()
DIRECTION_ORDER = ("right", "left", "down", "up")
GLYPH = {"right": "⇒", "left": "⇐", "down": "⇓", "up": "⇑"}

DIR_RE = re.compile(
    r"DIRECTION frame=(-?\d+) left=([-\d.]+) top=([-\d.]+) width=([-\d.]+) "
    r"height=([-\d.]+) glyph=(\S*) flowx=([-\d.]+) flowy=([-\d.]+) text=(.*)"
)
VISUAL_RE = re.compile(
    r"VISUAL frame=(-?\d+) w=(\d+) h=(\d+) hit=(\d+) band_n=(\d+) "
    r"max_r=(\d+) max_g=(\d+) max_b=(\d+) bg_r=(\d+) bg_g=(\d+) bg_b=(\d+) bg_n=(\d+)"
)
NVOF_RE = re.compile(r"NVOF frame=(-?\d+) mem=(-?\d+)")
HIP_RE = re.compile(
    r"FLOW_ANOMALY_HIP name=(.*) arch=(\S+) pciBusID=(\d+) pciDeviceID=(\d+) "
    r"integrated=(\d+) device=(\d+)"
)
COMPILE_RE = re.compile(r"onnx compiled backend=(\S+) target=(\S+)")


def load_manifest() -> dict:
    return json.loads(MANIFEST_PATH.read_text())


def run(command, **kwargs):
    result = subprocess.run(command, check=False, **kwargs)
    if result.returncode != 0:
        raise RuntimeError(f"command failed ({result.returncode}): {' '.join(map(str, command))}")
    return result


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    digest.update(path.read_bytes())
    return digest.hexdigest()


def kfd_pids() -> list[int]:
    try:
        text = subprocess.check_output(["fuser", "/dev/kfd"], stderr=subprocess.STDOUT, text=True)
    except subprocess.CalledProcessError as exc:
        text = exc.output or ""
    return [int(item) for item in re.findall(r"\d+", text)]


def gpu_agents(text: str) -> list[dict]:
    agents = []
    for chunk in re.split(r"\n(?=Agent \d+)", text):
        if not chunk.startswith("Agent "):
            continue

        def field(label: str) -> str:
            match = re.search(rf"^\s*{re.escape(label)}:\s*(.+)$", chunk, re.M)
            return match.group(1).strip() if match else ""

        agents.append(
            {
                "name": field("Name"),
                "marketing": field("Marketing Name"),
                "device_type": field("Device Type"),
                "chip": field("Chip ID"),
            }
        )
    return agents


def select_7900_xt(text: str) -> dict:
    chosen = None
    for agent in gpu_agents(text):
        if agent["device_type"] != "GPU":
            continue
        if agent["name"] != "gfx1100":
            continue
        if "0x744c" not in agent["chip"].lower():
            continue
        if "7900 XT" not in agent["marketing"]:
            continue
        chosen = agent
        break
    if not chosen:
        raise RuntimeError("rocminfo has no gfx1100 GPU with chip 0x744c and marketing 7900 XT")
    return chosen


def read_render_identity() -> dict | None:
    node = Path("/sys/class/drm/renderD128/device")
    if not Path("/dev/kfd").exists() or not node.is_dir():
        return None
    vendor = (node / "vendor").read_text().strip().lower()
    device = (node / "device").read_text().strip().lower()
    return {"vendor": vendor, "device": device, "render_node": "renderD128"}


def assert_host_gpu() -> dict:
    if os.environ.get("HIP_VISIBLE_DEVICES"):
        raise RuntimeError("parent HIP_VISIBLE_DEVICES is set; refuse to guess which GPU that is")
    identity = read_render_identity()
    if identity is None:
        raise SystemExit(77)
    if identity["vendor"] != "0x1002" or identity["device"] != "0x744c":
        raise RuntimeError(
            f"renderD128 is {identity['vendor']}:{identity['device']}, want 0x1002:0x744c"
        )
    rocminfo = subprocess.check_output(
        ["env", "-u", "HIP_VISIBLE_DEVICES", "/opt/rocm/bin/rocminfo"], text=True
    )
    agent = select_7900_xt(rocminfo)
    identity.update(agent)
    return identity


def flow_matches(motion: str, flowx: float, flowy: float, flow_min: float) -> bool:
    if motion == "right":
        return flowx > flow_min and abs(flowy) < abs(flowx)
    if motion == "left":
        return flowx < -flow_min and abs(flowy) < abs(flowx)
    if motion == "up":
        return flowy > flow_min and abs(flowx) < abs(flowy)
    if motion == "down":
        return flowy < -flow_min and abs(flowx) < abs(flowy)
    return False


def channel_matches(motion: str, red: int, green: int, blue: int, minimum: int) -> bool:
    """The per-pixel predicate lives in the observer. A yellow edge pixel can
    raise another channel's maximum without changing the hue of the band."""
    if motion == "right":
        return red >= minimum
    if motion == "left":
        return green >= minimum and blue >= minimum
    if motion == "up":
        return green >= minimum
    if motion == "down":
        return blue >= minimum
    return False


def parse_trace(text: str) -> dict:
    return {
        "direction": [
            {
                "frame": int(m.group(1)),
                "left": float(m.group(2)),
                "top": float(m.group(3)),
                "width": float(m.group(4)),
                "height": float(m.group(5)),
                "glyph": m.group(6),
                "flowx": float(m.group(7)),
                "flowy": float(m.group(8)),
                "text": m.group(9).strip(),
            }
            for m in DIR_RE.finditer(text)
        ],
        "visual": [
            {
                "frame": int(m.group(1)),
                "w": int(m.group(2)),
                "h": int(m.group(3)),
                "hit": int(m.group(4)),
                "band_n": int(m.group(5)),
                "max_r": int(m.group(6)),
                "max_g": int(m.group(7)),
                "max_b": int(m.group(8)),
                "bg_r": int(m.group(9)),
                "bg_g": int(m.group(10)),
                "bg_b": int(m.group(11)),
                "bg_n": int(m.group(12)),
            }
            for m in VISUAL_RE.finditer(text)
        ],
        "nvof": [
            {"frame": int(m.group(1)), "mem": int(m.group(2))} for m in NVOF_RE.finditer(text)
        ],
        "hip": [
            {
                "name": m.group(1).strip(),
                "arch": m.group(2),
                "integrated": int(m.group(5)),
                "device": int(m.group(6)),
            }
            for m in HIP_RE.finditer(text)
        ],
        "compile": [
            {"backend": m.group(1), "target": m.group(2)} for m in COMPILE_RE.finditer(text)
        ],
    }


def _near(got: float, want: float, tol: float) -> bool:
    return abs(got - want) <= tol


def evaluate(text: str, motion: str, manifest: dict) -> dict:
    spec = manifest["directions"][motion]
    tol = manifest["tolerances"]
    frame = manifest["frame"]
    corridor = spec["corridor"]
    glyph = spec["glyph"]
    if glyph != GLYPH[motion]:
        raise RuntimeError(f"{motion}: manifest glyph does not match the direction table")
    if "ERROR from element" in text or "Elements could not be linked" in text:
        raise RuntimeError(f"{motion}: pipeline error")
    if "Decodebin did not pick nvidia decoder" in text or "could not be created" in text:
        raise RuntimeError(f"{motion}: an element was missing")
    if "VISUAL_MAP_FAIL" in text:
        raise RuntimeError(f"{motion}: nvofvisual pixels were not readable")
    if "End of stream" not in text:
        raise RuntimeError(f"{motion}: app did not reach EOS")
    if "FLOW_ANOMALY_PARSER" not in text:
        raise RuntimeError(f"{motion}: custom parser did not run")
    trace = parse_trace(text)
    if not trace["hip"] or any(
        row["arch"] != "gfx1100" or row["integrated"] != 0 or row["device"] != 0
        for row in trace["hip"]
    ):
        raise RuntimeError(f"{motion}: HIP device is not gfx1100 device 0")
    if any("gfx1103" in row["arch"] for row in trace["hip"]):
        raise RuntimeError(f"{motion}: HIP selected the 780M")
    if not trace["compile"] or any(
        row["backend"] != "migraphx" or row["target"] != "gpu" for row in trace["compile"]
    ):
        raise RuntimeError(f"{motion}: ONNX compile was not migraphx/gpu")
    if any(
        row["backend"] == "dummy" or row["target"] in {"ref", "unrecorded", "none"}
        for row in trace["compile"]
    ):
        raise RuntimeError(f"{motion}: compile target is not the GPU")

    rows = sorted(trace["direction"], key=lambda row: row["frame"])
    started = False
    good = 0
    for row in rows:
        if not started and row["glyph"] == "":
            continue
        started = True
        if row["glyph"] != glyph or glyph not in row["text"]:
            raise RuntimeError(
                f"{motion}: frame {row['frame']} glyph {row['glyph']!r} text {row['text']!r}"
            )
        if not flow_matches(motion, row["flowx"], row["flowy"], tol["flow_min"]):
            raise RuntimeError(f"{motion}: frame {row['frame']} flow {row['flowx']},{row['flowy']}")
        if not (
            _near(row["left"], corridor[0], tol["rect_px"])
            and _near(row["top"], corridor[1], tol["rect_px"])
            and _near(row["width"], corridor[2], tol["rect_px"])
            and _near(row["height"], corridor[3], tol["rect_px"])
        ):
            raise RuntimeError(
                f"{motion}: frame {row['frame']} rect {row['left']},{row['top']} "
                f"{row['width']}x{row['height']} is not the corridor"
            )
        good += 1
    if good < tol["min_motion_frames"]:
        raise RuntimeError(f"{motion}: {good} direction frames, need {tol['min_motion_frames']}")

    visuals = sorted(trace["visual"], key=lambda row: row["frame"])
    if not visuals:
        raise RuntimeError(f"{motion}: no rendered pixels")
    visual_good = 0
    visual_started = False
    for row in visuals:
        if row["w"] != frame["width"] or row["h"] != frame["height"]:
            raise RuntimeError(f"{motion}: visual {row['w']}x{row['h']} is not the mux size")
        if row["bg_n"] <= 0 or max(row["bg_r"], row["bg_g"], row["bg_b"]) > tol["background_max"]:
            raise RuntimeError(f"{motion}: frame {row['frame']} background is not static")
        hit_ok = (
            row["hit"] >= tol["hue_pixels_min"]
            and row["band_n"] > 0
            and channel_matches(
                motion, row["max_r"], row["max_g"], row["max_b"], tol["hue_channel_min"]
            )
        )
        if not visual_started and not hit_ok:
            continue
        visual_started = True
        if not hit_ok:
            raise RuntimeError(
                f"{motion}: frame {row['frame']} pixels hit={row['hit']} "
                f"rgb={row['max_r']},{row['max_g']},{row['max_b']}"
            )
        visual_good += 1
    if visual_good < tol["min_motion_frames"]:
        raise RuntimeError(
            f"{motion}: {visual_good} visual frames, need {tol['min_motion_frames']}"
        )

    if not trace["nvof"] or any(row["mem"] != 2 for row in trace["nvof"]):
        raise RuntimeError(f"{motion}: nvof did not stay on device memory (CUDA_DEVICE=2)")
    if len(trace["nvof"]) < tol["min_motion_frames"]:
        raise RuntimeError(f"{motion}: too few nvof frames")
    return {"direction_frames": good, "visual_frames": visual_good}


def write_model(path: Path, manifest: dict) -> None:
    import numpy as np
    import onnx
    from onnx import TensorProto, helper

    net = manifest["network"]
    weight = helper.make_tensor(
        "W", TensorProto.FLOAT, [1, net["c"], 1, 1], np.zeros(net["c"], np.float32)
    )
    graph = helper.make_graph(
        [
            helper.make_node(
                "Conv", ["input", "W"], ["output"], kernel_shape=[1, 1], pads=[0, 0, 0, 0]
            )
        ],
        "anomaly_corridor",
        [
            helper.make_tensor_value_info(
                "input", TensorProto.FLOAT, [1, net["c"], net["h"], net["w"]]
            )
        ],
        [helper.make_tensor_value_info("output", TensorProto.FLOAT, [1, 1, net["h"], net["w"]])],
        [weight],
    )
    model = helper.make_model(graph, opset_imports=[helper.make_opsetid("", net["opset"])])
    onnx.save(model, path)


def _texture(lx: int, ly: int) -> int:
    return 40 + ((lx * 374761393 + ly * 668265263) & 255) % 200


def write_clip(path: Path, motion: str, manifest: dict) -> None:
    spec = manifest["directions"][motion]
    frame = manifest["frame"]
    box = manifest["object"]["size"]
    step = manifest["object"]["step_px"]
    width = frame["width"]
    height = frame["height"]
    blank = bytearray(width * height * 3)
    command = [
        "ffmpeg",
        "-y",
        "-loglevel",
        "error",
        "-f",
        "rawvideo",
        "-pix_fmt",
        "rgb24",
        "-s",
        f"{width}x{height}",
        "-r",
        str(frame["fps"]),
        "-i",
        "pipe:0",
        "-an",
        "-c:v",
        "libx264",
        "-pix_fmt",
        "yuv420p",
        "-g",
        str(frame["count"]),
        "-bf",
        "0",
        str(path),
    ]
    proc = subprocess.Popen(command, stdin=subprocess.PIPE)
    assert proc.stdin is not None
    for index in range(frame["count"]):
        if motion == "right":
            ox, oy = spec["x0"] + step * index, spec["y0"]
        elif motion == "left":
            ox, oy = spec["x0"] - step * index, spec["y0"]
        elif motion == "down":
            ox, oy = spec["x0"], spec["y0"] + step * index
        else:
            ox, oy = spec["x0"], spec["y0"] - step * index
        raw = bytearray(blank)
        for ly in range(box):
            row = (oy + ly) * width
            for lx in range(box):
                value = _texture(lx, ly)
                pixel = (row + ox + lx) * 3
                raw[pixel : pixel + 3] = bytes((value, value, value))
        proc.stdin.write(raw)
    proc.stdin.close()
    if proc.wait() != 0:
        raise RuntimeError(f"ffmpeg failed for {motion}")


def write_config(path: Path, model: Path, parser: Path, manifest: dict) -> None:
    net = manifest["network"]
    path.write_text(
        "\n".join(
            [
                "[property]",
                "gpu-id=0",
                "net-scale-factor=1",
                "model-color-format=0",
                f"onnx-file={model}",
                "batch-size=1",
                "network-mode=0",
                "network-type=0",
                "num-detected-classes=1",
                "interval=0",
                "gie-unique-id=1",
                f"infer-dims={net['c']};{net['h']};{net['w']}",
                "cluster-mode=4",
                "maintain-aspect-ratio=0",
                "symmetric-padding=0",
                "process-mode=1",
                f"custom-lib-path={parser}",
                "parse-bbox-func-name=NvDsInferParseCustomAnomalyCorridor",
                "",
                "[class-attrs-all]",
                "pre-cluster-threshold=0.10",
                "topk=20",
                "",
            ]
        )
    )


def library(build: Path, name: str) -> Path:
    matches = list(build.rglob(f"lib{name}.a"))
    if len(matches) != 1:
        raise RuntimeError(f"required {name} library missing or ambiguous in {build}")
    return matches[0]


def build_plugins(build: Path) -> None:
    run(
        [
            "ninja",
            "-C",
            str(build),
            "-j8",
            "gstnvinfer",
            "gstnvof",
            "gstnvvideoconvert",
            "gstnvmultistream",
            "gstnvmultistreamtiler",
            "gstnvdsosd",
            "gstnveglglessink",
            "gstnvv4l2dec",
            "gst_helper",
            "nvds_meta",
            "nvdsgst_meta",
            "nvbufsurface",
        ]
    )


def compile_parser(work: Path) -> Path:
    parser = work / "libanomaly_parser.so"
    run(
        [
            "g++",
            "-shared",
            "-fPIC",
            "-O2",
            "-std=c++17",
            f"-I{ROOT / 'includes'}",
            f"-I{ROOT / 'src/libs/gstelements/nvinfer'}",
            str(HERE / "fixed_parser.cpp"),
            "-o",
            str(parser),
        ]
    )
    return parser


def compile_direction(build: Path, work: Path) -> Path:
    plugin = work / "libnvdsgst_dsdirection.so"
    flags = subprocess.check_output(
        ["pkg-config", "--cflags", "gstreamer-1.0", "gstreamer-base-1.0", "gstreamer-video-1.0"],
        text=True,
    ).split()
    libs = subprocess.check_output(
        ["pkg-config", "--libs", "gstreamer-1.0", "gstreamer-base-1.0", "gstreamer-video-1.0"],
        text=True,
    ).split()
    run(
        [
            "g++",
            "-shared",
            "-fPIC",
            "-O2",
            "-std=c++17",
            '-DDS_VERSION="6.0.0"',
            f"-I{PLUGIN_DIR}",
            f"-I{ROOT / 'includes'}",
            *flags,
            str(PLUGIN_DIR / "gstdsdirection.cpp"),
            str(PLUGIN_DIR / "dsdirection_lib/dsdirection_lib.cpp"),
            "-Wl,--no-undefined",
            "-Wl,--start-group",
            str(library(build, "nvdsgst_meta")),
            str(library(build, "nvds_meta")),
            "-Wl,--end-group",
            *libs,
            *ARCHIVE_LDFLAGS,
            "-o",
            str(plugin),
        ]
    )
    return plugin


def compile_app(build: Path, work: Path) -> Path:
    app = work / "deepstream-anomaly-detection-app"
    flags = subprocess.check_output(
        ["pkg-config", "--cflags", "gstreamer-1.0", "gstreamer-video-1.0"], text=True
    ).split()
    libs = subprocess.check_output(
        ["pkg-config", "--libs", "gstreamer-1.0", "gstreamer-video-1.0"], text=True
    ).split()
    # libnvbufsurface.a carries the VA/DRM/EGL backends; a static archive
    # brings no link dependencies of its own.
    surface_libs = subprocess.check_output(
        ["pkg-config", "--libs", "libdrm", "libva", "libva-drm", "gbm", "egl"], text=True
    ).split()
    shutil.copy2(APP_C, work / "deepstream_anomaly_detection_test.c")
    run(
        [
            "cc",
            "-O2",
            f"-I{HERE}",
            f"-I{ROOT / 'includes'}",
            f"-I{PLUGIN_DIR / 'dsdirection_lib'}",
            "-I/opt/rocm/include",
            *flags,
            str(work / "deepstream_anomaly_detection_test.c"),
            str(HERE / "cuda_hip_shim.c"),
            str(HERE / "observer.c"),
            "-Wl,--wrap=gst_element_factory_make",
            "-Wl,--start-group",
            str(library(build, "gst_helper")),
            str(library(build, "nvdsgst_meta")),
            str(library(build, "nvds_meta")),
            str(library(build, "nvbufsurface")),
            "-Wl,--end-group",
            *libs,
            *surface_libs,
            "-L/opt/rocm/lib",
            "-lamdhip64",
            "-ldl",
            "-lpthread",
            *ARCHIVE_LDFLAGS,
            "-lm",
            "-o",
            str(app),
        ]
    )
    return app


def child_env(
    cache: Path, plugins: Path, direction_plugin: Path, manifest: dict, spec: dict
) -> dict:
    plugins = plugins.resolve()
    direction_plugin = direction_plugin.resolve()
    cache = cache.resolve()
    env = os.environ.copy()
    env.pop("MAINSTREAM_INFER_PROVIDER", None)
    env.pop("WAYLAND_DISPLAY", None)
    env.pop("DISPLAY", None)
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["GST_DEBUG"] = "nvinfer:4"
    env["GST_DEBUG_NO_COLOR"] = "1"
    env["MAINSTREAM_MXR_CACHE"] = str(cache)
    previous = env.get("GST_PLUGIN_PATH", "")
    env["GST_PLUGIN_PATH"] = os.pathsep.join(
        item for item in (str(plugins), str(direction_plugin.parent), previous) if item
    )
    ld = env.get("LD_LIBRARY_PATH", "")
    if "/opt/rocm/lib" not in ld.split(":"):
        env["LD_LIBRARY_PATH"] = "/opt/rocm/lib" + (":" + ld if ld else "")
    frame = manifest["frame"]
    env["FLOW_ANOMALY_FRAME_W"] = str(frame["width"])
    env["FLOW_ANOMALY_FRAME_H"] = str(frame["height"])
    env["FLOW_ANOMALY_BOX"] = str(manifest["object"]["size"])
    env["FLOW_ANOMALY_STEP"] = str(manifest["object"]["step_px"])
    env["FLOW_ANOMALY_CORRIDOR"] = ",".join(str(item) for item in spec["corridor"])
    return env


def launch_direction(app: Path, clip: Path, cwd: Path, env: dict, motion: str, spec: dict) -> str:
    if kfd_pids():
        raise RuntimeError(f"/dev/kfd is busy before {motion}: {kfd_pids()}")
    child = dict(env)
    child["FLOW_ANOMALY_MOTION"] = motion
    child["FLOW_ANOMALY_X0"] = str(spec["x0"])
    child["FLOW_ANOMALY_Y0"] = str(spec["y0"])
    proc = subprocess.run(
        [str(app), clip.as_uri()],
        cwd=cwd,
        env=child,
        text=True,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        timeout=360,
        check=False,
    )
    sys.stdout.write(proc.stdout)
    if proc.returncode != 0:
        raise RuntimeError(f"{motion}: app exited {proc.returncode}")
    return proc.stdout


def gpu_accept(build: Path) -> None:
    build = build.resolve()
    manifest = load_manifest()
    shipped = SHIPPED_CFG.read_text()
    if "resnet18_trafficcamnet_pruned.onnx" not in shipped:
        raise RuntimeError("shipped anomaly config no longer points at the NVIDIA ResNet18")
    if (
        "nveglglessink" not in APP_C.read_text()
        or 'PGIE_CONFIG_FILE  "dsanomaly_pgie_config.txt"' not in APP_C.read_text()
    ):
        raise RuntimeError("anomaly app source does not match the unmodified contract")
    identity = assert_host_gpu()
    build_plugins(build)
    work = Path(tempfile.mkdtemp(prefix="flow_anomaly-"))
    model = work / "corridor.onnx"
    write_model(model, manifest)
    parser = compile_parser(work)
    direction = compile_direction(build, work)
    app = compile_app(build, work)
    write_config(work / "dsanomaly_pgie_config.txt", model, parser, manifest)
    counts = []
    for motion in DIRECTION_ORDER:
        clip = work / f"{motion}.mp4"
        write_clip(clip, motion, manifest)
        cache = work / f"mxr-{motion}"
        cache.mkdir()
        env = child_env(
            cache, build / "gst-plugins", direction, manifest, manifest["directions"][motion]
        )
        print(f"FLOW_ANOMALY_RUN motion={motion} uri={clip.as_uri()} cache={cache}", flush=True)
        log = launch_direction(app, clip, work, env, motion, manifest["directions"][motion])
        counts.append(evaluate(log, motion, manifest))
    print(
        "flow_anomaly_amd PASS directions=right,left,down,up pipeline=anomaly eos=1 "
        "backend=libmigraphx_c target=gpu "
        "device=1002:744c gfx1100 renderD128 "
        f"model={sha256(model)} app={sha256(APP_C)} config={sha256(SHIPPED_CFG)} "
        f"frames={','.join(str(item['direction_frames']) for item in counts)} "
        f"visuals={','.join(str(item['visual_frames']) for item in counts)} "
        f"marketing={identity['marketing']}",
        flush=True,
    )
    shutil.rmtree(work, ignore_errors=True)


def main() -> None:
    global APP_C, SHIPPED_CFG, PLUGIN_DIR
    parser = argparse.ArgumentParser()
    parser.add_argument("mode", choices=("gpu-accept",))
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--reference-apps", type=Path)
    args = parser.parse_args()
    if args.reference_apps:
        anomaly = args.reference_apps.resolve() / "anomaly"
        APP_C = (
            anomaly / "apps/deepstream-anomaly-detection-test/deepstream_anomaly_detection_test.c"
        )
        SHIPPED_CFG = anomaly / "apps/deepstream-anomaly-detection-test/dsanomaly_pgie_config.txt"
        PLUGIN_DIR = anomaly / "plugins/gst-dsdirection"
    if args.mode == "gpu-accept":
        gpu_accept(args.build)


if __name__ == "__main__":
    try:
        main()
    except SystemExit:
        raise
    except Exception as exc:
        print(f"FLOW_ANOMALY_FAIL: {exc}", file=sys.stderr)
        raise SystemExit(1) from exc
