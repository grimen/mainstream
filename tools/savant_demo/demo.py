#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""mainstream flagship Savant demo:  just savant-demo

Runs tools/savant_demo/module.yml, an unmodified-Savant module, on the AMD
backend: uridecodebin reads the road-traffic clip, YOLO11n (ONNX through
MIGraphX) detects people and vehicles, the open IOU tracker numbers them,
Savant's NvDsDrawFunc draws the boxes, and the H.264 frames leave through
Savant's ZeroMQ sink into Savant's own video-files sink adapter.

Result: <out>/road-traffic/<clip name>/video.mov plus metadata.json with every
object, its label, confidence and track ID ("object_id"). Run tools/savant_demo/setup.sh
(just savant-setup) first.
"""

import argparse
import json
import os
import shutil
import signal
import subprocess
import sys
import sysconfig
import tempfile
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SAVANT = ROOT / "examples" / "savant"
HERE = Path(__file__).resolve().parent
SOURCE_ID = "road-traffic"
# DeepStream's untracked object ID (2**64 - 1), also as a signed value
UNTRACKED = (None, -1, 2**64 - 1)


def join_paths(*parts):
    """os.pathsep-join, skipping empty parts: an empty entry means the cwd."""
    return os.pathsep.join(str(part) for part in parts if part)


def environment(build, work, video, out):
    """Process environment for the module and the sink adapter."""
    env = dict(os.environ)
    for name in ("LD_PRELOAD", "DISPLAY", "WAYLAND_DISPLAY"):
        env.pop(name, None)
    env["PATH"] = join_paths("/opt/rocm/bin", env.get("PATH"))
    env["PYTHONPATH"] = os.pathsep.join(
        [
            sysconfig.get_path("purelib"),
            str(ROOT / "src/bindings"),
            str(build / "savant"),
            str(SAVANT),
            str(SAVANT / "gst_plugins/python"),
            str(SAVANT / "adapters/gst/gst_plugins/python"),
        ]
    )
    import savant_rs

    savant_rs_dir = Path(savant_rs.__path__[0])
    env["LD_LIBRARY_PATH"] = join_paths(
        *[
            str(build / "libs"),
            str(build / "savant"),
            str(savant_rs_dir.parent / "savant_rs.libs"),
            "/opt/rocm/lib",
            env.get("LD_LIBRARY_PATH"),
        ]
    )
    env["GST_PLUGIN_PATH"] = os.pathsep.join(
        [
            str(build / "gst-plugins"),
            str(SAVANT / "gst_plugins"),
            str(SAVANT / "adapters/gst/gst_plugins"),
            # libgstpython.so when setup.sh had no root to install it
            str(Path(sys.prefix) / "gst-python"),
        ]
    )
    cache = build / "savant_demo-cache"
    for directory in ("mxr", "downloads", "cupy", "numba"):
        (cache / directory).mkdir(parents=True, exist_ok=True)
    env.update(
        PROJECT_PATH=str(SAVANT),
        GST_REGISTRY=str(work / "registry.bin"),
        HIP_VISIBLE_DEVICES=env.get("HIP_VISIBLE_DEVICES", "0"),
        MAINSTREAM_CPU_NVMM_ALIAS="0",
        MAINSTREAM_VA_RENDER_DEVICE=env.get("MAINSTREAM_VA_RENDER_DEVICE", "128"),
        MAINSTREAM_SAMPLE_ROOT=str(build),
        MAINSTREAM_MXR_CACHE=str(cache / "mxr"),
        MODEL_PATH=str(cache / "models"),
        DOWNLOAD_PATH=str(cache / "downloads"),
        CUPY_CACHE_DIR=str(cache / "cupy"),
        NUMBA_CACHE_DIR=str(cache / "numba"),
        LOGLEVEL=env.get("LOGLEVEL", "INFO"),
        PYTHONUNBUFFERED="1",
        PYTHONNOUSERSITE="1",  # see setup.sh
        # module.yml
        SOURCE_ID=SOURCE_ID,
        URI=video.resolve().as_uri(),
        MODEL_DIR=str(work / "model"),
        TRACKER_LIB=str(build / "libs/libnvds_nvmot_iou.so"),
        TRACKER_CONFIG=str(ROOT / "src/libs/tracker/iou/config_tracker_IOU.yml"),
        ZMQ_SINK_ENDPOINT=f"dealer+bind:ipc://{work / 'sink.ipc'}",
        # adapters/gst/sinks/video_files.py
        ZMQ_ENDPOINT=f"router+connect:ipc://{work / 'sink.ipc'}",
        DIR_LOCATION=str(out / "%source_id" / video.stem),
        SKIP_FRAMES_WITHOUT_OBJECTS="false",
        CHUNK_SIZE="0",
    )
    return env


def launch(command, env, log):
    return subprocess.Popen(
        [str(part) for part in command],
        cwd=SAVANT,
        env=env,
        stdout=log,
        stderr=subprocess.STDOUT,
        start_new_session=True,
    )


def stop(process):
    if process.poll() is not None:
        return
    os.killpg(process.pid, signal.SIGTERM)
    try:
        process.wait(timeout=20)
    except subprocess.TimeoutExpired:
        os.killpg(process.pid, signal.SIGKILL)
        process.wait(timeout=10)


def read_frames(out):
    """Frames written so far by the video-files sink (one JSON object per line)."""
    frames = []
    for path in out.glob("*/*/metadata.json"):
        for line in path.read_text(errors="replace").splitlines():
            try:
                value = json.loads(line)
            except json.JSONDecodeError:
                continue
            if isinstance(value, dict):
                frames.append(value)
    return frames


def summary(frames):
    video = [frame for frame in frames if frame.get("schema") != "EndOfStream"]
    labels, tracks = {}, set()
    for frame in video:
        for obj in frame.get("objects") or (frame.get("metadata") or {}).get("objects") or []:
            if not isinstance(obj, dict):
                continue
            # savant-rs names the producing element "model_name" or "namespace"
            if obj.get("model_name", obj.get("namespace")) not in (None, "detector"):
                continue
            label = str(obj.get("label"))
            labels[label] = labels.get(label, 0) + 1
            # Savant's JSON carries the nvtracker ID as "object_id"
            track = obj.get("object_id")
            if track not in UNTRACKED:
                tracks.add((label, track))
    return len(video), labels, tracks


def check(build, video):
    missing = [
        path
        for path in (
            SAVANT / "savant",
            build / "gst-plugins",
            build / "savant/pygstsavantframemeta",
            build / "libs/libnvds_nvmot_iou.so",
            ROOT / "tests/models/yolo11n.onnx",
            video,
        )
        if not path.exists()
    ]
    if missing:
        names = "\n  ".join(str(path) for path in missing)
        sys.exit(f"missing:\n  {names}\nrun `just savant-setup` first")


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build", type=Path, default=ROOT / "build")
    parser.add_argument(
        "--video", type=Path, default=ROOT / "tests/fixtures/savant_demo/road_traffic.mp4"
    )
    parser.add_argument("--out", type=Path, default=ROOT / "build/savant_demo")
    parser.add_argument("--timeout", type=float, default=900, help="seconds (default 900)")
    args = parser.parse_args()
    build = args.build.resolve()
    out = args.out.resolve()
    check(build, args.video)

    # Replace only what an earlier run wrote, never the rest of --out.
    out.mkdir(parents=True, exist_ok=True)
    shutil.rmtree(out / SOURCE_ID, ignore_errors=True)
    for log in ("module.log", "sink.log"):
        (out / log).unlink(missing_ok=True)
    work = Path(tempfile.mkdtemp(prefix="savant-demo-"))
    (work / "model").mkdir()
    shutil.copy(ROOT / "tests/models/yolo11n.onnx", work / "model/yolo11n.onnx")
    env = environment(build, work, args.video, out)
    module_log = (out / "module.log").open("w")
    sink_log = (out / "sink.log").open("w")

    sink = launch([sys.executable, SAVANT / "adapters/gst/sinks/video_files.py"], env, sink_log)
    module = launch(
        [sys.executable, "-m", "savant.entrypoint", HERE / "module.yml"], env, module_log
    )
    print(f"module running; logs in {out}/module.log (first run compiles the model)")
    started = time.monotonic()
    shown = -1
    status = 1
    try:
        while True:
            frames = read_frames(out)
            count, _, _ = summary(frames)
            if count // 100 != shown // 100:
                shown = count
                print(f"  {count} frames", flush=True)
            if any(frame.get("schema") == "EndOfStream" for frame in frames):
                status = 0
                break
            for name, process in (("module", module), ("sink", sink)):
                if process.poll() is not None:
                    print(f"{name} exited with {process.returncode}; see {out}/{name}.log")
                    return 1
            if time.monotonic() - started > args.timeout:
                print(f"no end of stream after {args.timeout:.0f} s; see {out}/module.log")
                return 1
            time.sleep(1)
    except KeyboardInterrupt:
        print("interrupted")
    finally:
        stop(module)
        time.sleep(1)
        stop(sink)
        module_log.close()
        sink_log.close()
        shutil.rmtree(work, ignore_errors=True)

    count, labels, tracks = summary(read_frames(out))
    elapsed = time.monotonic() - started
    print(f"\n{count} frames in {elapsed:.0f} s (including model compile on first run)")
    for label, hits in sorted(labels.items(), key=lambda item: -item[1]):
        ids = sum(1 for track_label, _ in tracks if track_label == label)
        print(f"  {label:<11} {hits:>6} detections  {ids:>4} tracks")
    for path in sorted(out.glob("*/*/video.*")):
        print(f"video: {path}")
    return status


if __name__ == "__main__":
    sys.exit(main())
