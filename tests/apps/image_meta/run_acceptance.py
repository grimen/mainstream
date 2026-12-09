#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 mainstream contributors
"""AMD acceptance for the unmodified deepstream-image-meta-test binary.

There is no skip path. A missing plugin, a busy KFD, the wrong GPU, a
dummy nvinfer passthrough, or a crop JPEG whose decoded size is not the
detector bbox fails the process.
"""
from __future__ import annotations

import hashlib
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path

from make_detector import BH, BW, CX, CY, INFER_H, INFER_W, build

MUX_W = 1920
MUX_H = 1080
FRAME_COUNT = 12
# The app encodes a full frame while its probe counter is <= 10.
FRAME_ENCODE_WINDOW = 11
REQUIRED_PLUGINS = (
    "gstnvinfer.so",
    "gstnvmultistream.so",
    "gstnvmultistreamtiler.so",
    "gstnvvideoconvert.so",
    "gstnvdsosd.so",
    "gstnvv4l2dec.so",
    "gstnveglglessink.so",
)
OBJECT_LINE = re.compile(
    r"Frame Number = (\d+) Number of objects = (\d+) "
    r"Vehicle Count = (\d+) Person Count = (\d+)"
)
ENC_OBJECT = re.compile(r"^(\d+)_0_1_Vehicle_(\d+)x(\d+)\.jpg$")
ENC_FRAME = re.compile(r"^(\d+)_0_0_FRAME_(\d+)x(\d+)\.jpg$")
OSD_OBJECT = re.compile(r"^OSD_(\d+)_0_1_Vehicle\.jpg$")
OSD_FRAME = re.compile(r"^OSD_frame_(\d+)_0\.jpg$")


def fail(message: str) -> None:
    print(f"FAIL image_meta_amd: {message}", file=sys.stderr)
    raise SystemExit(1)


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def kfd_pids() -> set[int]:
    proc = subprocess.run(["fuser", "/dev/kfd"], capture_output=True, text=True)
    text = (proc.stdout or "") + (proc.stderr or "")
    # fuser appends an access letter, so a live pid looks like "402743m".
    return {int(match) for match in re.findall(r"\d+", text)}


def expected_bbox() -> tuple[int, int, int, int]:
    """Integer crop the encoder takes from nvinfer's float32 net_to_frame."""
    import numpy as np

    infer_w = np.float32(INFER_W)
    infer_h = np.float32(INFER_H)
    sx = infer_w / np.float32(MUX_W)
    sy = infer_h / np.float32(MUX_H)
    left = np.float32(CX) - np.float32(BW) * np.float32(0.5)
    top = np.float32(CY) - np.float32(BH) * np.float32(0.5)
    values = (
        int(left / sx),
        int(top / sy),
        int(np.float32(BW) / sx),
        int(np.float32(BH) / sy),
    )
    if values != (800, 440, 320, 200):
        fail(f"bbox formula drifted from 800,440,320,200 to {values}")
    return values


def jpeg_size(path: Path) -> tuple[int, int]:
    data = path.read_bytes()
    if len(data) < 4 or not data.startswith(b"\xff\xd8") or not data.endswith(b"\xff\xd9"):
        fail(f"{path.name} is not a JPEG")
    index = 2
    while index + 9 < len(data):
        if data[index] != 0xFF:
            fail(f"{path.name} has a corrupt marker")
        marker = data[index + 1]
        index += 2
        if marker in (0xD8, 0xD9):
            continue
        if index + 2 > len(data):
            break
        length = int.from_bytes(data[index : index + 2], "big")
        if marker in (0xC0, 0xC1, 0xC2):
            height = int.from_bytes(data[index + 3 : index + 5], "big")
            width = int.from_bytes(data[index + 5 : index + 7], "big")
            return width, height
        index += length
    fail(f"{path.name} has no SOF dimensions")
    return (0, 0)


def decode_jpeg(path: Path) -> None:
    run = subprocess.run(
        [
            "gst-launch-1.0",
            "-q",
            "filesrc",
            f"location={path}",
            "!",
            "jpegdec",
            "!",
            "fakesink",
        ],
        capture_output=True,
        text=True,
        env={**os.environ, "GST_PLUGIN_PATH": ""},
    )
    if run.returncode != 0:
        fail(f"jpegdec rejected {path.name}: {run.stderr.strip()}")


def gpu_identity() -> str:
    sysfs = Path("/sys/class/drm/renderD128/device")
    vendor = (sysfs / "vendor").read_text().strip()
    device = (sysfs / "device").read_text().strip()
    pci = os.path.basename(os.path.realpath(sysfs))
    display = Path("/sys/class/drm/renderD129/device")
    display_device = (display / "device").read_text().strip() if display.is_dir() else ""
    if vendor.lower() != "0x1002" or device.lower() != "0x744c":
        fail(f"renderD128 is not the 7900 XT (vendor={vendor} device={device} pci={pci})")
    if display_device.lower() in ("", "0x744c"):
        fail(f"renderD129 is not a separate display GPU (device={display_device})")
    rocminfo_env = os.environ.copy()
    rocminfo_env.pop("HIP_VISIBLE_DEVICES", None)
    rocminfo = subprocess.run(
        ["/opt/rocm/bin/rocminfo"],
        capture_output=True,
        text=True,
        check=False,
        env=rocminfo_env,
    )
    if rocminfo.returncode != 0:
        fail(f"rocminfo exited {rocminfo.returncode}")
    gpus = [
        block
        for block in rocminfo.stdout.split("*******")
        if re.search(r"Device Type:\s+GPU\b", block)
    ]
    if not gpus or "gfx1100" not in gpus[0] or "0x744c" not in gpus[0].lower():
        fail("HIP device 0 is not the 7900 XT gfx1100")
    if "780M" in gpus[0] or "gfx1103" in gpus[0]:
        fail("HIP device 0 is the display GPU")
    return "\n".join(
        [
            "HIP_VISIBLE_DEVICES=0",
            "renderD128",
            f"vendor {vendor}",
            f"device {device}",
            f"pci {pci}",
            "1002:744C",
            "Device Type: GPU",
            "gfx1100",
            "Chip ID: 0x744c",
            f"display_device {display_device}",
        ]
    )


def linked_jpegenc(binary: Path) -> None:
    readelf = subprocess.run(["readelf", "-d", str(binary)], capture_output=True, text=True)
    if readelf.returncode != 0:
        fail(f"readelf failed on {binary}")
    needed = re.findall(r"Shared library: \[([^\]]+)\]", readelf.stdout)
    if "libnvds_batch_jpegenc.so" not in needed:
        fail(f"image-meta binary is not linked to libnvds_batch_jpegenc.so ({needed})")
    print("linked libnvds_batch_jpegenc.so")


def generate_clip(path: Path) -> None:
    run = subprocess.run(
        [
            "gst-launch-1.0",
            "-q",
            "videotestsrc",
            "num-buffers=12",
            "pattern=white",
            "!",
            "video/x-raw,format=I420,width=320,height=240,framerate=30/1",
            "!",
            "x264enc",
            "tune=zerolatency",
            "speed-preset=ultrafast",
            "bframes=0",
            "key-int-max=12",
            "!",
            "h264parse",
            "!",
            "mp4mux",
            "!",
            "filesink",
            f"location={path}",
        ],
        capture_output=True,
        text=True,
        env={**os.environ, "GST_PLUGIN_PATH": ""},
    )
    if run.returncode != 0 or not path.is_file() or path.stat().st_size == 0:
        fail(f"clip generation failed: {run.stderr.strip()}")


def write_config(work: Path, model: Path) -> None:
    labels = work / "labels.txt"
    labels.write_text("Vehicle\nTwoWheeler\nPerson\nRoadSign\n")
    engine = work / "detector.engine"
    (work / "ds_image_meta_pgie_config.txt").write_text(
        "\n".join(
            [
                "[property]",
                "gpu-id=0",
                "net-scale-factor=0.00392156862745098",
                f"onnx-file={model}",
                f"model-engine-file={engine}",
                f"labelfile-path={labels}",
                "batch-size=1",
                "network-mode=0",
                "network-type=0",
                "num-detected-classes=4",
                "interval=0",
                "gie-unique-id=1",
                "process-mode=1",
                f"infer-dims=3;{INFER_H};{INFER_W}",
                "maintain-aspect-ratio=0",
                "symmetric-padding=0",
                "cluster-mode=2",
                "model-color-format=0",
                "",
                "[class-attrs-all]",
                "pre-cluster-threshold=0.2",
                "nms-iou-threshold=0.45",
                "topk=20",
                "",
            ]
        )
    )


def launch(binary: Path, plugin_dir: Path, work: Path, clip: Path) -> str:
    env = os.environ.copy()
    env.pop("HIP_VISIBLE_DEVICES", None)
    env["HIP_VISIBLE_DEVICES"] = "0"
    env["GST_PLUGIN_PATH"] = str(plugin_dir)
    env["GST_REGISTRY"] = str(work / "registry.bin")
    env["GST_DEBUG"] = "nvinfer:4"
    env["GST_DEBUG_NO_COLOR"] = "1"
    env.pop("DISPLAY", None)
    env.pop("WAYLAND_DISPLAY", None)
    env.pop("USE_NEW_NVSTREAMMUX", None)
    env.pop("MAINSTREAM_CPU_NVMM_ALIAS", None)
    lib = "/opt/rocm/lib"
    previous = env.get("LD_LIBRARY_PATH", "")
    env["LD_LIBRARY_PATH"] = lib if not previous else lib + ":" + previous
    cache = plugin_dir.parent / "mxr-image_meta"
    cache.mkdir(parents=True, exist_ok=True)
    env["MAINSTREAM_MXR_CACHE"] = str(cache)
    proc = subprocess.Popen(
        [str(binary), "0", f"file://{clip}"],
        cwd=work,
        env=env,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
    )
    saw = {"kfd": False}

    def watch_kfd() -> None:
        while proc.poll() is None:
            if proc.pid in kfd_pids():
                saw["kfd"] = True
            time.sleep(0.05)
        if proc.pid in kfd_pids():
            saw["kfd"] = True

    watcher = threading.Thread(target=watch_kfd, daemon=True)
    watcher.start()
    try:
        stdout, _ = proc.communicate(timeout=240)
    except subprocess.TimeoutExpired:
        proc.kill()
        stdout, _ = proc.communicate()
        sys.stdout.write(stdout or "")
        fail("unmodified app exceeded 240s")
    watcher.join()
    if proc.returncode != 0:
        sys.stdout.write(stdout or "")
        fail(f"unmodified app exited {proc.returncode}")
    if not saw["kfd"]:
        sys.stdout.write(stdout or "")
        fail(f"app pid {proc.pid} never opened /dev/kfd")
    print(f"kfd_pid {proc.pid}")
    return stdout or ""


def assert_run(log: str, work: Path, model: Path, bbox: tuple[int, int, int, int]) -> None:
    left, top, width, height = bbox
    print(log, end="" if log.endswith("\n") else "\n")
    if "End of stream" not in log:
        fail("app did not report End of stream")
    if "Decodebin did not pick nvidia decoder plugin" in log:
        fail("decoder pad lacks NVMM")
    if "ERROR from element" in log:
        fail("GStreamer error")
    if "dummy passthrough" in log or "trying ORT" in log:
        fail("nvinfer did not stay on the MIGraphX program")
    if "queued encode failed" in log or "Unable to create context" in log:
        fail("object encoder did not accept the surface")
    frames = [match.groups() for match in OBJECT_LINE.finditer(log)]
    if len(frames) < FRAME_ENCODE_WINDOW:
        fail(f"only {len(frames)} OSD frames; need the 11-frame encode window")
    for number, objects, vehicles, people in frames:
        if (objects, vehicles, people) != ("1", "1", "0"):
            fail(
                f"frame {number} objects={objects} vehicles={vehicles} people={people}; "
                "every detected object must be the one vehicle"
            )
    engine = work / "detector.engine"
    if not engine.is_file() or sha256(engine) != sha256(model):
        fail("model-engine-file was not written from the MIGraphX open path")
    enc_objects = {}
    enc_frames = {}
    osd_objects = {}
    osd_frames = {}
    for path in work.glob("*.jpg"):
        if match := ENC_OBJECT.match(path.name):
            enc_objects[int(match.group(1))] = path
        elif match := ENC_FRAME.match(path.name):
            enc_frames[int(match.group(1))] = path
        elif match := OSD_OBJECT.match(path.name):
            osd_objects[int(match.group(1))] = path
        elif match := OSD_FRAME.match(path.name):
            osd_frames[int(match.group(1))] = path
    detected = {int(number) for number, *_rest in frames}
    if set(enc_objects) != detected or set(osd_objects) != detected:
        fail(
            f"object JPEG frames enc={sorted(enc_objects)} osd={sorted(osd_objects)} "
            f"detected={sorted(detected)}"
        )
    if set(enc_frames) != set(range(FRAME_ENCODE_WINDOW)) or set(osd_frames) != set(
        range(FRAME_ENCODE_WINDOW)
    ):
        fail(f"frame JPEG window enc={sorted(enc_frames)} osd={sorted(osd_frames)}")
    for frame, path in sorted(enc_objects.items()):
        osd = osd_objects[frame]
        if path.read_bytes() != osd.read_bytes():
            fail(f"frame {frame} OSD object JPEG is not the encoder meta payload")
        decoded = jpeg_size(path)
        if decoded != (width, height):
            fail(f"frame {frame} object JPEG {decoded} is not bbox {width}x{height}")
        decode_jpeg(path)
        decode_jpeg(osd)
    for frame, path in sorted(enc_frames.items()):
        osd = osd_frames[frame]
        if path.read_bytes() != osd.read_bytes():
            fail(f"frame {frame} OSD frame JPEG is not the encoder meta payload")
        decoded = jpeg_size(path)
        if decoded != (MUX_W, MUX_H):
            fail(f"frame {frame} full-frame JPEG {decoded} is not {MUX_W}x{MUX_H}")
        decode_jpeg(path)
    print(
        f"image_meta_amd PASS objects={len(detected)} bbox={left},{top},{width}x{height} "
        f"frames={len(enc_frames)} device=1002:744c gfx1100 renderD128"
    )


def main() -> None:
    if len(sys.argv) != 4:
        fail("usage: run_acceptance.py BINARY PLUGIN_DIR REPO")
    binary = Path(sys.argv[1])
    plugin_dir = Path(sys.argv[2])
    repo = Path(sys.argv[3])
    app = repo / "src/apps/sample_apps/deepstream-image-meta-test/deepstream_image_meta_test.c"
    if not binary.is_file():
        fail(f"missing app binary {binary}")
    if not app.is_file():
        fail(f"missing unmodified app source {app}")
    for name in REQUIRED_PLUGINS:
        if not (plugin_dir / name).is_file():
            fail(f"required plugin absent: {plugin_dir / name}")
    if not Path("/dev/dri/renderD128").exists() or not Path("/dev/kfd").exists():
        fail("RX 7900 XT render node or /dev/kfd is absent")
    if os.environ.get("HIP_VISIBLE_DEVICES") not in (None, ""):
        fail("parent ctest must not set HIP_VISIBLE_DEVICES")
    if kfd_pids():
        fail("a KFD process is already using the GPU")
    print(f"app_source_sha256 {sha256(app)}")
    print(gpu_identity())
    linked_jpegenc(binary)
    bbox = expected_bbox()
    with tempfile.TemporaryDirectory(prefix="image_meta-") as temp:
        work = Path(temp)
        model = work / "detector.onnx"
        import onnx

        onnx.save(build(), model)
        clip = work / "clip.mp4"
        generate_clip(clip)
        write_config(work, model)
        log = launch(binary, plugin_dir, work, clip)
        assert_run(log, work, model, bbox)


if __name__ == "__main__":
    main()
